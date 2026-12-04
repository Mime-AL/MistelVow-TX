/* ESPNOW Broadcast-Only Example with NVS-stored PSK and epoch

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

/*
   This example only SENDS broadcast ESPNOW data.
   - All receive callbacks and parsing are removed.
   - PSK and epoch are loaded from NVS into RAM at startup
     (not compiled in, not yet used in the packet — reserved for
     application-layer HMAC authentication later).
   - Broadcast frames are NOT encrypted at the ESP-NOW link layer.
*/
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"
#include "esp_random.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_now.h"
#include "espnow_example.h"
#include "nvs_storage.h"

#define ESPNOW_MAXDELAY 512

static const char *TAG = "espnow_example";

static QueueHandle_t s_espnow_queue = NULL;

static uint8_t s_broadcast_mac[ESP_NOW_ETH_ALEN] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static uint16_t s_seq_num = 0;

/* PSK and epoch loaded from NVS at startup (reserved for HMAC use later) */
static uint8_t s_psk[PSK_LEN];
static uint32_t s_epoch = 0;

static void espnow_deinit(example_espnow_send_param_t *send_param);

/* WiFi should start before using ESPNOW */
static void wifi_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(ESPNOW_WIFI_MODE));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_channel(CONFIG_ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE));

#if CONFIG_ESPNOW_ENABLE_LONG_RANGE
    ESP_ERROR_CHECK(esp_wifi_set_protocol(ESPNOW_WIFI_IF, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_LR));
#endif
}

/* Send callback — called in WiFi task, just post status to our queue */
static void espnow_send_cb(const esp_now_send_info_t *tx_info, esp_now_send_status_t status)
{
    if (tx_info == NULL) {
        ESP_LOGE(TAG, "Send cb arg error");
        return;
    }

    esp_now_send_status_t evt = status;
    if (xQueueSend(s_espnow_queue, &evt, ESPNOW_MAXDELAY) != pdTRUE) {
        ESP_LOGW(TAG, "Send queue fail");
    }
}

/* Prepare one broadcast packet into send_param->buffer.
 * Packet layout: [type:1][payload:len-1]. Payload is filled with random bytes for now. */
static void espnow_data_prepare(example_espnow_send_param_t *send_param)
{
    example_espnow_data_t *buf = (example_espnow_data_t *)send_param->buffer;

    assert(send_param->len >= (int)sizeof(example_espnow_data_t));

    buf->type = EXAMPLE_ESPNOW_DATA_BROADCAST;
    /* Fill payload with random values (placeholder — hash goes here later) */
    esp_fill_random(buf->payload, send_param->len - sizeof(example_espnow_data_t));
}

static void espnow_broadcast_task(void *pvParameter)
{
    example_espnow_send_param_t *send_param = (example_espnow_send_param_t *)pvParameter;
    esp_now_send_status_t status;

    vTaskDelay(5000 / portTICK_PERIOD_MS);
    ESP_LOGI(TAG, "Start sending broadcast data (epoch=%lu)", (unsigned long)s_epoch);

    /* Send the first packet */
    espnow_data_prepare(send_param);
    if (esp_now_send(send_param->dest_mac, send_param->buffer, send_param->len) != ESP_OK) {
        ESP_LOGE(TAG, "Initial send error");
        espnow_deinit(send_param);
        vTaskDelete(NULL);
    }

    while (xQueueReceive(s_espnow_queue, &status, portMAX_DELAY) == pdTRUE) {
        ESP_LOGD(TAG, "Send cb status=%d", status);

        if (send_param->count > 0) {
            send_param->count--;
            if (send_param->count == 0) {
                ESP_LOGI(TAG, "Send done");
                espnow_deinit(send_param);
                vTaskDelete(NULL);
            }
        }

        if (send_param->delay > 0) {
            vTaskDelay(send_param->delay / portTICK_PERIOD_MS);
        }

        ESP_LOGI(TAG, "Broadcast #%d", s_seq_num++);

        espnow_data_prepare(send_param);
        if (esp_now_send(send_param->dest_mac, send_param->buffer, send_param->len) != ESP_OK) {
            ESP_LOGE(TAG, "Send error");
            espnow_deinit(send_param);
            vTaskDelete(NULL);
        }
    }
}

static esp_err_t espnow_init(void)
{
    example_espnow_send_param_t *send_param;

    s_espnow_queue = xQueueCreate(ESPNOW_QUEUE_SIZE, sizeof(esp_now_send_status_t));
    if (s_espnow_queue == NULL) {
        ESP_LOGE(TAG, "Create queue fail");
        return ESP_FAIL;
    }

    /* Initialize ESPNOW — only register send callback, NO receive callback */
    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_send_cb(espnow_send_cb));
    /* esp_now_register_recv_cb intentionally NOT called */

#if CONFIG_ESPNOW_ENABLE_POWER_SAVE
    ESP_ERROR_CHECK(esp_now_set_wake_window(CONFIG_ESPNOW_WAKE_WINDOW));
    ESP_ERROR_CHECK(esp_wifi_connectionless_module_set_wake_interval(CONFIG_ESPNOW_WAKE_INTERVAL));
#endif

    /* NOTE: esp_now_set_pmk() is intentionally NOT called.
     * Broadcast peers cannot be encrypted at the ESP-NOW link layer.
     * PSK from NVS is reserved for application-layer HMAC. */

    /* Add broadcast peer (encrypt = false, mandatory for broadcast) */
    esp_now_peer_info_t *peer = malloc(sizeof(esp_now_peer_info_t));
    if (peer == NULL) {
        ESP_LOGE(TAG, "Malloc peer fail");
        vQueueDelete(s_espnow_queue);
        s_espnow_queue = NULL;
        esp_now_deinit();
        return ESP_FAIL;
    }
    memset(peer, 0, sizeof(esp_now_peer_info_t));
    peer->channel  = CONFIG_ESPNOW_CHANNEL;
    peer->ifidx    = ESPNOW_WIFI_IF;
    peer->encrypt  = false;   /* broadcast must be unencrypted */
    memcpy(peer->peer_addr, s_broadcast_mac, ESP_NOW_ETH_ALEN);
    ESP_ERROR_CHECK(esp_now_add_peer(peer));
    free(peer);

    /* Allocate send parameters */
    send_param = malloc(sizeof(example_espnow_send_param_t));
    if (send_param == NULL) {
        ESP_LOGE(TAG, "Malloc send_param fail");
        vQueueDelete(s_espnow_queue);
        s_espnow_queue = NULL;
        esp_now_deinit();
        return ESP_FAIL;
    }
    memset(send_param, 0, sizeof(example_espnow_send_param_t));
    send_param->count  = CONFIG_ESPNOW_SEND_COUNT;
    send_param->delay  = CONFIG_ESPNOW_SEND_DELAY;
    send_param->len    = CONFIG_ESPNOW_SEND_LEN;
    send_param->buffer = malloc(CONFIG_ESPNOW_SEND_LEN);
    if (send_param->buffer == NULL) {
        ESP_LOGE(TAG, "Malloc buffer fail");
        free(send_param);
        vQueueDelete(s_espnow_queue);
        s_espnow_queue = NULL;
        esp_now_deinit();
        return ESP_FAIL;
    }
    memcpy(send_param->dest_mac, s_broadcast_mac, ESP_NOW_ETH_ALEN);

    xTaskCreate(espnow_broadcast_task, "espnow_bcast", 4096, send_param, 4, NULL);

    return ESP_OK;
}

static void espnow_deinit(example_espnow_send_param_t *send_param)
{
    free(send_param->buffer);
    free(send_param);
    vQueueDelete(s_espnow_queue);
    s_espnow_queue = NULL;
    esp_now_deinit();
}

void app_main(void)
{
    /* Initialize NVS flash */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* Open our NVS namespace and load PSK + epoch into RAM */
    ESP_ERROR_CHECK(nvs_storage_init());

    /* On first boot the NVS is empty, so the Kconfig default is written.
     * After that the values live in NVS and can be updated at runtime. */
    const uint8_t default_psk[PSK_LEN] = CONFIG_ESPNOW_DEFAULT_PSK;
    ESP_ERROR_CHECK(nvs_storage_get_psk(s_psk, default_psk));
    ESP_ERROR_CHECK(nvs_storage_get_epoch(&s_epoch));
    ESP_LOGI(TAG, "Loaded from NVS — epoch=%lu, PSK[0..3]=%02x %02x %02x %02x",
             (unsigned long)s_epoch, s_psk[0], s_psk[1], s_psk[2], s_psk[3]);

    wifi_init();
    espnow_init();
}
