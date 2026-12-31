/* ESPNOW Broadcast-Only Example with NVS config and AT commands

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

/*
   - Only SENDS broadcast ESPNOW frames (all receive code removed).
   - Broadcast is triggered by an external interrupt (ISR), not polled.
   - Only the ISR-trigger frame (short strobe, gro=0 flash=0) is
     PRE-COMPUTED and cached in RAM. The ISR path only does:
     xTaskNotifyFromISR -> task wakes -> esp_now_send(cached frame).
     No HMAC is computed on the ISR path.
   - Parameter broadcasts (AT+TEST, AT+SENDPWR, AT config-set commands)
     are built on the fly in task context (gro=1), with flash bit per kind.
   - The cache is rebuilt (HMAC re-computed in task context) only when
     parameters change: after each send (counter++), or after an AT
     command modifies the config.
   - Broadcast frames are NOT encrypted at the ESP-NOW link layer.
   - All config lives in RAM (device_cfg_t), loaded from NVS at boot,
     saved back to NVS only on shutdown.
*/
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "nvs_flash.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_now.h"
#include "psa/crypto.h"
#include "espnow_example.h"
#include "nvs_storage.h"
#include "broadcast.h"
#include "at_cmd.h"
#include "channel_scan.h"

static const char *TAG = "espnow_example";

/* Broadcast task handle: the ISR notifies it directly (direct-to-task
 * notification is lighter on the hot path than a queue). */
static TaskHandle_t s_bcast_task = NULL;

/* Spinlock protecting s_cfg (single-core C5: critical section = IRQs off) */
static portMUX_TYPE s_cfg_lock = portMUX_INITIALIZER_UNLOCKED;

/* Pre-computed ISR-trigger frame cache, protected by s_frame_lock.
 * Always the short strobe frame (gro=0, flash=0, 14 bytes).
 * The ISR-triggered path sends this directly — no HMAC on the hot path.
 * Parameter broadcasts (gro=1) are built on the fly, not cached. */
static portMUX_TYPE s_frame_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_frame[BCAST_FRAME_MAX];
static int s_frame_len = 0;

static uint8_t s_broadcast_mac[ESP_NOW_ETH_ALEN] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

/* Global runtime config — loaded from NVS, modified by AT commands, saved on shutdown */
static device_cfg_t s_cfg;

/* WiFi should start before using ESPNOW */
static void wifi_init(uint8_t channel)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(ESPNOW_WIFI_MODE));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE));

    /* 11n (HT) must be enabled for the MCS rates used by ESPNOW.
     * Long-range (LR) only when Kconfig asks for it. */
    uint8_t protocol = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N;
#if CONFIG_ESPNOW_ENABLE_LONG_RANGE
    protocol |= WIFI_PROTOCOL_LR;
#endif
    ESP_ERROR_CHECK(esp_wifi_set_protocol(ESPNOW_WIFI_IF, protocol));
}

/* Rebuild the pre-computed ISR-trigger frame cache from current s_cfg.
 * The cached frame is always the short strobe frame (gro=0, flash=0).
 * Called in TASK context only (HMAC is not ISR-safe and takes time).
 * Safe to call from AT task or broadcast task. */
static void rebuild_frame_cache(void)
{
    device_cfg_t snap;
    uint8_t tmp[BCAST_FRAME_MAX];

    /* Snapshot cfg under critical section */
    portENTER_CRITICAL(&s_cfg_lock);
    memcpy(&snap, &s_cfg, sizeof(snap));
    portEXIT_CRITICAL(&s_cfg_lock);

    /* Compute frame (HMAC) outside the critical section */
    int len = bcast_build_frame(&snap, 0, 0, tmp);
    if (len <= 0) {
        ESP_LOGE(TAG, "Frame build failed");
        return;
    }

    /* Publish to cache under critical section */
    portENTER_CRITICAL(&s_frame_lock);
    memcpy(s_frame, tmp, len);
    s_frame_len = len;
    portEXIT_CRITICAL(&s_frame_lock);
}

/* Send the cached frame. Called in task context (esp_now_send not ISR-safe).
 * Returns frame length (>0) or -1 on error. */
static int send_cached_frame(void)
{
    uint8_t buf[BCAST_FRAME_MAX];
    int len;

    portENTER_CRITICAL(&s_frame_lock);
    len = s_frame_len;
    if (len > 0) memcpy(buf, s_frame, len);
    portEXIT_CRITICAL(&s_frame_lock);

    if (len <= 0) return -1;

    /* Hot path: send FIRST, log after. UART output on the ISR-triggered
     * path would delay esp_now_send by milliseconds at 115200 baud.
     * esp_now_send copies the data internally before returning, so buf is
     * safe to reuse once the call returns. */
    if (esp_now_send(s_broadcast_mac, buf, len) != ESP_OK) {
        ESP_LOGE(TAG, "Send error");
        return -1;
    }

    uint32_t epoch;
    uint8_t counter;
    portENTER_CRITICAL(&s_cfg_lock);
    epoch = s_cfg.epoch;
    counter = s_cfg.counter;
    portEXIT_CRITICAL(&s_cfg_lock);
    ESP_LOGI(TAG, "Broadcast cached ISR frame len=%d epoch=%lu counter=%d",
             len, (unsigned long)epoch, counter);
    return len;
}

/* Common post-send step: counter++ and rebuild cache for the NEXT frame.
 * Called in task context after a frame has been sent. */
static void after_send(void)
{
    portENTER_CRITICAL(&s_cfg_lock);
    s_cfg.counter = (uint8_t)(s_cfg.counter + 1);
    portEXIT_CRITICAL(&s_cfg_lock);
    rebuild_frame_cache();
}

/* Build and send ONE frame of the given kind in task context (HMAC ok here).
 * Used by AT+TEST (gro=1, flash=0 strobe with parameters), AT+SENDPWR and
 * AT config-set commands (gro=1, flash=1 config transfer, no flash).
 * On success the counter is incremented and the ISR frame cache rebuilt.
 * Returns frame length (>0) or -1 on error / while a scan is running. */
static int send_frame(uint8_t gro, uint8_t flash)
{
    /* Broadcasting is paused while a channel scan is running */
    if (channel_scan_is_active()) return -1;

    device_cfg_t snap;
    uint8_t tmp[BCAST_FRAME_MAX];

    portENTER_CRITICAL(&s_cfg_lock);
    memcpy(&snap, &s_cfg, sizeof(snap));
    portEXIT_CRITICAL(&s_cfg_lock);

    int len = bcast_build_frame(&snap, gro, flash, tmp);
    if (len <= 0) return -1;

    /* Send first, log after (same reasoning as the ISR hot path). */
    if (esp_now_send(s_broadcast_mac, tmp, len) != ESP_OK) {
        ESP_LOGE(TAG, "Send error");
        return -1;
    }
    ESP_LOGI(TAG, "Broadcast frame len=%d epoch=%lu counter=%d gro=%d flash=%d",
             len, (unsigned long)snap.epoch, snap.counter, gro, flash);
    after_send();   /* counter++ + rebuild ISR cache */
    return len;
}

/* ISR-safe trigger: call from GPIO interrupt handler to send one broadcast.
 * The frame is already pre-computed — this path only notifies the task.
 * The notification value is incremented per trigger so N rapid triggers
 * are never merged into fewer sends (same semantics as the old queue). */
void IRAM_ATTR espnow_trigger_broadcast(void)
{
    if (s_bcast_task == NULL) return;
    /* Broadcasting is paused while AT+SCAN is running: drop the trigger
     * (single atomic byte load, ISR-safe). */
    if (channel_scan_is_active()) return;
    BaseType_t higher_prio_woke = pdFALSE;
    xTaskNotifyFromISR(s_bcast_task, 1, eIncrement, &higher_prio_woke);
    if (higher_prio_woke) {
        portYIELD_FROM_ISR();
    }
}

/* Highest-priority broadcast task: woken immediately by ISR trigger.
 * Sends the cached frame directly (no HMAC on this path), then
 * increments counter and rebuilds the cache for the next trigger. */
static void espnow_broadcast_task(void *pvParameter)
{
    ESP_LOGI(TAG, "Broadcast task ready (devid=%d epoch=%lu)",
             s_cfg.devid, (unsigned long)s_cfg.epoch);

    for (;;) {
        /* Block until at least one trigger; returns the accumulated trigger
         * count and clears the notification value. Each pending trigger
         * sends exactly one frame (counter++ per send). */
        uint32_t pending = ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (pending--) {
            send_cached_frame();   /* hot path: no HMAC, just esp_now_send */
            after_send();          /* counter++ + rebuild cache (HMAC, task context) */
        }
    }
}

/* Apply a new working channel immediately (AT+RADIO=): switch the WiFi
 * primary channel, then update the broadcast peer's channel so the next
 * esp_now_send goes out on the new channel. Called in AT task context,
 * outside any lock; refused while a scan is running (checked by caller). */
static esp_err_t apply_radio_channel(uint8_t ch)
{
    esp_err_t err = esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_channel(%d) failed: %s", ch, esp_err_to_name(err));
        return err;
    }

    esp_now_peer_info_t peer;
    memset(&peer, 0, sizeof(peer));
    peer.channel  = ch;
    peer.ifidx    = ESPNOW_WIFI_IF;
    peer.encrypt  = false;
    memcpy(peer.peer_addr, s_broadcast_mac, ESP_NOW_ETH_ALEN);
    err = esp_now_mod_peer(&peer);
    if (err == ESP_ERR_ESPNOW_NOT_FOUND) {
        err = esp_now_add_peer(&peer);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "update broadcast peer channel failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Re-assert the fixed TX rate (HT20 MCS3 LGI); peer modification should
     * not drop it, but this only runs on AT+RADIO= so the cost is irrelevant. */
    wifi_tx_rate_config_t rate_cfg = {
        .phymode = WIFI_PHY_MODE_HT20,
        .rate    = WIFI_PHY_RATE_MCS3_LGI,
        .ersu    = false,
        .dcm     = false,
    };
    return esp_now_set_peer_rate_config(s_broadcast_mac, &rate_cfg);
}

static esp_err_t espnow_init(void)
{
    /* Initialize ESPNOW — broadcast only, no receive/send callback needed */
    ESP_ERROR_CHECK(esp_now_init());

#if CONFIG_ESPNOW_ENABLE_POWER_SAVE
    ESP_ERROR_CHECK(esp_now_set_wake_window(CONFIG_ESPNOW_WAKE_WINDOW));
    ESP_ERROR_CHECK(esp_wifi_connectionless_module_set_wake_interval(CONFIG_ESPNOW_WAKE_INTERVAL));
#endif

    /* NOTE: esp_now_set_pmk() intentionally NOT called.
     * Broadcast cannot be encrypted at the ESP-NOW link layer;
     * PSK is used only for application-layer HMAC in the frame. */

    /* Add broadcast peer (encrypt = false, mandatory for broadcast) */
    esp_now_peer_info_t peer;
    memset(&peer, 0, sizeof(peer));
    peer.channel  = s_cfg.wifi_ch;
    peer.ifidx    = ESPNOW_WIFI_IF;
    peer.encrypt  = false;
    memcpy(peer.peer_addr, s_broadcast_mac, ESP_NOW_ETH_ALEN);
    ESP_ERROR_CHECK(esp_now_add_peer(&peer));

    /* Send all ESPNOW broadcasts at HT MCS3 with long GI (802.11n HT20,
     * 26 Mbps @ 20 MHz). LGI = 800 ns guard interval: slightly lower rate
     * than SGI, much more robust at distance / through obstacles. */
    wifi_tx_rate_config_t rate_cfg = {
        .phymode = WIFI_PHY_MODE_HT20,
        .rate    = WIFI_PHY_RATE_MCS3_LGI,
        .ersu    = false,
        .dcm     = false,
    };
    ESP_ERROR_CHECK(esp_now_set_peer_rate_config(s_broadcast_mac, &rate_cfg));

    /* Highest-priority task so ISR trigger is serviced with minimal latency.
     * Keep the handle: the ISR notifies this task directly. */
    if (xTaskCreate(espnow_broadcast_task, "espnow_bcast", 4096, NULL,
                    configMAX_PRIORITIES - 1, &s_bcast_task) != pdPASS) {
        ESP_LOGE(TAG, "Create broadcast task fail");
        return ESP_FAIL;
    }

    return ESP_OK;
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

    /* PSA Crypto is required for HMAC-SHA256 (psa_mac_compute) */
    ESP_ERROR_CHECK(psa_crypto_init());

    /* Open NVS namespace and load ALL config into RAM.
     * On first boot the Kconfig default PSK is used and written to NVS.
     * From then on, runtime AT changes live in RAM and are only
     * persisted by nvs_storage_save_all() on shutdown. */
    ESP_ERROR_CHECK(nvs_storage_init());
    /* Copy the Kconfig default PSK safely: truncate to PSK_LEN if the
     * configured string is longer (e.g. stale sdkconfig value).
     * memcpy + strnlen avoids the -Wstringop-truncation warning. */
    uint8_t default_psk[PSK_LEN] = {0};
    size_t psk_str_len = strnlen(CONFIG_ESPNOW_DEFAULT_PSK, PSK_LEN);
    memcpy(default_psk, CONFIG_ESPNOW_DEFAULT_PSK, psk_str_len);
    ESP_ERROR_CHECK(nvs_storage_load_all(&s_cfg, default_psk));
    /* Import the PSK as the cached HMAC key once; AT+PSK= re-imports it.
     * Must happen after psa_crypto_init() and before the first frame build. */
    ESP_ERROR_CHECK(bcast_hmac_set_key(s_cfg.psk));
    ESP_LOGI(TAG, "Config: devid=%d epoch=%lu counter=%d freq=%d ch=%d PSK=%.6s...",
             s_cfg.devid, (unsigned long)s_cfg.epoch, s_cfg.counter,
             s_cfg.freq, s_cfg.wifi_ch, s_cfg.psk);

    wifi_init(s_cfg.wifi_ch);
    espnow_init();

    /* Pre-compute the first frame so the ISR path never computes HMAC */
    rebuild_frame_cache();

    /* AT+TEST / AT+SENDPWR / AT config-set commands send one frame of the
     * requested kind via send_frame(); AT config changes rebuild the ISR
     * frame cache */
    at_cmd_set_broadcast_sender(send_frame);
    at_cmd_set_cfg_changed_cb(rebuild_frame_cache);
    at_cmd_set_channel_updater(apply_radio_channel);

    /* Start AT command interface on external UART1 (IO3 TX / IO4 RX, 115200 8N1);
     * UART0 console remains the debug terminal */
    at_cmd_start(&s_cfg, &s_cfg_lock);
}
