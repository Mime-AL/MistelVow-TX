#include "channel_scan.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_ieee802154.h"
#include <string.h>

static const char *TAG = "channel_scan";

/* Scan order: 2.4 GHz ch1-13, then the 5 GHz channels allowed by
 * ATProtocol.md (non-DFS only). */
static const uint8_t s_scan_ch[SCAN_CH_COUNT] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
    36, 40, 44, 48, 149, 153, 157, 161, 165,
};

/* Phase timing */
#define SCAN_SETTLE_MS       10    /* 802.11 channel-switch settle, not counted */
#define SCAN_BLE_MS          500   /* BLE full-band scan window */
#define DOT15_SETTLE_MS      5    /* 802.15.4 channel-switch settle */
#define DOT15_DWELL_MS       30    /* dwell per 802.15.4 channel 11-26 */

/* Cross-protocol weights: one BLE advertising report counts as
 * BLE_WEIGHT x rssi_weight(), one 802.15.4 frame as DOT15_WEIGHT x rssi_weight(). */
#define BLE_WEIGHT           2
#define DOT15_WEIGHT         1

/* 2.4 GHz channels are 20 MHz wide on a 5 MHz raster, so channels within
 * +/-4 (i.e. +/-20 MHz) spectrally overlap: busy-ness of a 2.4 GHz channel
 * sums the busy values of all 2.4 GHz channels in its overlap window. */
#define CH24_OVERLAP_CH      4

/* channel number -> index into s_scan_ch (0xFF = not scanned) */
static uint8_t s_ch_index[256];

/* Per scanned WiFi channel (22 entries, 2.4G = idx 0-12, 5G = idx 13-21):
 * s_counts = raw 802.11 frame count (log only),
 * s_busy   = RSSI-weighted busy value (802.11 + BLE + 802.15.4 merged). */
static volatile uint32_t s_counts[SCAN_CH_COUNT];
static volatile uint32_t s_busy[SCAN_CH_COUNT];

/* BLE / 802.15.4 hits mapped onto 2.4 GHz WiFi channels (idx = wifi ch - 1) */
static volatile uint32_t s_extra24[13];
static volatile uint32_t s_ble_total;    /* BLE adv weight before spreading */
static volatile uint32_t s_ble_pkts;
static volatile uint32_t s_dot15_pkts;

volatile uint8_t g_channel_scan_active = 0;

static portMUX_TYPE s_scan_lock = portMUX_INITIALIZER_UNLOCKED;
static channel_scan_done_fn s_done_cb = NULL;
static void *s_done_ctx = NULL;

/* ---------- RSSI weight ---------- */

/* 256-entry lookup: index = rssi(dBm) + 128. Stronger signal = bigger
 * weight (a strong frame interferes more); near-noise-floor frames count
 * as nothing. rssi >= 0 (incl. HCI "127 = invalid") gets weight 0. */
static uint8_t s_rssi_w[256];

static void rssi_weight_table_init(void)
{
    for (int r = -128; r <= 127; r++) {
        uint8_t w = 0;
        if (r >= -50)      w = 8;
        else if (r >= -65) w = 4;
        else if (r >= -75) w = 2;
        else if (r >= -85) w = 1;
        s_rssi_w[r + 128] = w;
    }
}

static inline uint8_t rssi_weight(int rssi)
{
    if (rssi >= 0) return 0;
    if (rssi < -128) rssi = -128;
    return s_rssi_w[rssi + 128];
}

/* center frequency (MHz) -> nearest 2.4 GHz WiFi channel 1-13
 * wifi ch n center = 2407 + 5n MHz; integer rounding, no float */
static inline int freq_to_wifi_ch(int mhz)
{
    int ch = (2 * mhz - 4814 + 5) / 10;
    if (ch < 1) return 1;
    if (ch > 13) return 13;
    return ch;
}

/* ---------- Phase A: 802.11 promiscuous ---------- */

static void promiscuous_rx_cb(void *buf, wifi_promiscuous_pkt_type_t type)
{
    (void)type;
    const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
    uint8_t idx = s_ch_index[pkt->rx_ctrl.channel];
    if (idx < SCAN_CH_COUNT) {
        s_counts[idx]++;
        s_busy[idx] += rssi_weight(pkt->rx_ctrl.rssi);
    }
}

static void wifi_scan_phase(uint8_t orig_primary, wifi_second_chan_t orig_second)
{
    wifi_promiscuous_filter_t filter = { .filter_mask = WIFI_PROMIS_FILTER_MASK_ALL };
    esp_wifi_set_promiscuous_filter(&filter);
    esp_wifi_set_promiscuous_rx_cb(promiscuous_rx_cb);
    esp_wifi_set_promiscuous(true);

    ESP_LOGI(TAG, "phase A: 802.11, %d ch x %d ms", SCAN_CH_COUNT, SCAN_DWELL_MS);

    for (int i = 0; i < SCAN_CH_COUNT; i++) {
        esp_wifi_set_channel(s_scan_ch[i], WIFI_SECOND_CHAN_NONE);
        vTaskDelay(pdMS_TO_TICKS(SCAN_SETTLE_MS));
        s_counts[i] = 0;
        s_busy[i] = 0;
        vTaskDelay(pdMS_TO_TICKS(SCAN_DWELL_MS));
        ESP_LOGI(TAG, "  wifi ch %3d: %lu frames, busy %lu",
                 s_scan_ch[i], (unsigned long)s_counts[i], (unsigned long)s_busy[i]);
    }

    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(NULL);
    esp_wifi_set_channel(orig_primary, orig_second);   /* restore working channel */
}

/* ---------- Phase B: BLE advertising scan (full 2.4G band) ---------- */

static SemaphoreHandle_t s_ble_sem;   /* PARAM_SET_COMPLETE / START_COMPLETE / STOP_COMPLETE */

static void ble_gap_cb(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
    switch (event) {
    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
        xSemaphoreGive(s_ble_sem);
        break;
    case ESP_GAP_BLE_SCAN_RESULT_EVT:
        if (param->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_RES_EVT) {
            s_ble_pkts++;
            s_ble_total += BLE_WEIGHT * rssi_weight(param->scan_rst.rssi);
        }
        break;
    case ESP_GAP_BLE_SCAN_STOP_COMPLETE_EVT:
        xSemaphoreGive(s_ble_sem);
        break;
    default:
        break;
    }
}

static void ble_scan_phase(void)
{
    ESP_LOGI(TAG, "phase B: BLE scan %d ms", SCAN_BLE_MS);

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    if (esp_bt_controller_init(&bt_cfg) != ESP_OK) goto out;
    if (esp_bt_controller_enable(ESP_BT_MODE_BLE) != ESP_OK) goto out_ctrl;
    if (esp_bluedroid_init() != ESP_OK) goto out_ctrl;
    if (esp_bluedroid_enable() != ESP_OK) goto out_host;

    esp_ble_gap_register_callback(ble_gap_cb);
    s_ble_sem = xSemaphoreCreateBinary();
    s_ble_total = 0;
    s_ble_pkts = 0;

    esp_ble_scan_params_t params = {
        .scan_type          = BLE_SCAN_TYPE_ACTIVE,
        .own_addr_type      = BLE_ADDR_TYPE_PUBLIC,
        .scan_filter_policy = BLE_SCAN_FILTER_ALLOW_ALL,
        .scan_interval      = 0x50,   /* 50 ms */
        .scan_window        = 0x50,   /* 50 ms -> 100% duty cycle */
        .scan_duplicate     = BLE_SCAN_DUPLICATE_ENABLE,  /* one adv event (3 adv ch) reported once */
    };
    esp_ble_gap_set_scan_params(&params);
    xSemaphoreTake(s_ble_sem, pdMS_TO_TICKS(1000));     /* wait PARAM_SET_COMPLETE */
    esp_ble_gap_start_scanning(0);                      /* 0 = scan until stopped */
    xSemaphoreTake(s_ble_sem, pdMS_TO_TICKS(1000));     /* wait START_COMPLETE */

    vTaskDelay(pdMS_TO_TICKS(SCAN_BLE_MS));

    esp_ble_gap_stop_scanning();
    xSemaphoreTake(s_ble_sem, pdMS_TO_TICKS(1000));     /* wait STOP_COMPLETE */
    vSemaphoreDelete(s_ble_sem);
    s_ble_sem = NULL;

    esp_bluedroid_disable();
out_host:
    esp_bluedroid_deinit();
out_ctrl:
    esp_bt_controller_disable();
    esp_bt_controller_deinit();
out:
    /* A BLE advertiser hops over the whole 2.4G band and an advertising report
     * does not tell which of the 3 advertising channels (2402/2426/2480 MHz)
     * carried it, so spread the total BLE weight evenly over ch1-13. */
    uint32_t per = s_ble_total / 13;
    for (int i = 0; i < 13; i++) s_extra24[i] += per;
    ESP_LOGI(TAG, "  BLE: %lu adv reports, weight %lu (spread %lu/ch)",
             (unsigned long)s_ble_pkts, (unsigned long)s_ble_total, (unsigned long)per);
}

/* ---------- Phase C: IEEE 802.15.4 promiscuous (ch 11-26) ---------- */

/* Runs in ISR context: table lookup + accumulate only. */
static void IRAM_ATTR dot15_rx_done_cb(uint8_t *data, esp_ieee802154_frame_info_t *info)
{
    (void)data;
    /* 15.4 ch k (11-26) center = 2350 + 5k MHz -> nearest WiFi channel */
    int wch = freq_to_wifi_ch(2350 + 5 * info->channel);
    s_dot15_pkts++;
    s_extra24[wch - 1] += DOT15_WEIGHT * rssi_weight(info->rssi);
}

static void dot15_scan_phase(void)
{
    ESP_LOGI(TAG, "phase C: 802.15.4 ch 11-26 x %d ms", DOT15_DWELL_MS);

    esp_ieee802154_event_cb_list_t cb_list = {0};
    cb_list.rx_done_cb = dot15_rx_done_cb;
    esp_ieee802154_event_callback_list_register(cb_list);   /* before enable */

    if (esp_ieee802154_enable() != ESP_OK) {
        esp_ieee802154_event_callback_list_unregister();
        ESP_LOGE(TAG, "  802.15.4 enable failed");
        return;
    }
    esp_ieee802154_set_promiscuous(true);
    s_dot15_pkts = 0;

    for (int ch = 11; ch <= 26; ch++) {
        uint32_t before = s_dot15_pkts;
        esp_ieee802154_set_channel((uint8_t)ch);
        vTaskDelay(pdMS_TO_TICKS(DOT15_SETTLE_MS));
        vTaskDelay(pdMS_TO_TICKS(DOT15_DWELL_MS));
        ESP_LOGI(TAG, "  15.4 ch %d (wifi ch %d): %lu frames",
                 ch, freq_to_wifi_ch(2350 + 5 * ch),
                 (unsigned long)(s_dot15_pkts - before));
    }

    esp_ieee802154_set_promiscuous(false);
    esp_ieee802154_disable();
    esp_ieee802154_event_callback_list_unregister();
    ESP_LOGI(TAG, "  802.15.4: %lu frames total", (unsigned long)s_dot15_pkts);
}

/* ---------- merge + rank ---------- */

static uint32_t channel_busy(int i)
{
    uint8_t ch = s_scan_ch[i];
    if (ch > 13) {
        return s_busy[i];                   /* 5 GHz: no 2.4G overlap, no BLE/15.4 */
    }
    uint32_t busy = 0;
    for (int j = 0; j < SCAN_CH_COUNT; j++) {
        if (s_scan_ch[j] > 13) continue;
        int d = (int)s_scan_ch[j] - (int)ch;
        if (d < 0) d = -d;
        if (d <= CH24_OVERLAP_CH) {
            busy += s_busy[j];
        }
    }
    return busy;
}

/* Sort scanned channels by busy-ness ascending (ties: lower channel number
 * first) and pick the SCAN_BEST_COUNT most idle ones. */
static void pick_best_channels(int best[SCAN_BEST_COUNT])
{
    uint32_t busy[SCAN_CH_COUNT];
    int order[SCAN_CH_COUNT];
    for (int i = 0; i < SCAN_CH_COUNT; i++) {
        busy[i] = channel_busy(i);
        order[i] = i;
    }

    /* insertion sort on a 22-element array */
    for (int i = 1; i < SCAN_CH_COUNT; i++) {
        int key = order[i];
        uint32_t key_busy = busy[key];
        int j = i - 1;
        while (j >= 0) {
            bool swap = (busy[order[j]] > key_busy) ||
                        (busy[order[j]] == key_busy && s_scan_ch[order[j]] > s_scan_ch[key]);
            if (!swap) break;
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }

    for (int i = 0; i < SCAN_BEST_COUNT; i++) {
        best[i] = s_scan_ch[order[i]];
    }
}

/* ---------- scan task ---------- */

static void scan_task(void *arg)
{
    (void)arg;
    uint8_t orig_primary = 1;
    wifi_second_chan_t orig_second = WIFI_SECOND_CHAN_NONE;
    int best[SCAN_BEST_COUNT] = {0};

    rssi_weight_table_init();
    for (int i = 0; i < 256; i++) s_ch_index[i] = 0xFF;
    for (int i = 0; i < SCAN_CH_COUNT; i++) s_ch_index[s_scan_ch[i]] = (uint8_t)i;
    for (int i = 0; i < 13; i++) s_extra24[i] = 0;

    esp_wifi_get_channel(&orig_primary, &orig_second);

    /* Phase A: 802.11 promiscuous per-channel dwell */
    wifi_scan_phase(orig_primary, orig_second);
    /* Phase B: BLE advertising scan (own BT init/deinit) */
    ble_scan_phase();
    /* Phase C: 802.15.4 promiscuous over ch 11-26 */
    dot15_scan_phase();

    /* merge BLE / 802.15.4 hits into the 2.4 GHz busy values */
    for (int i = 0; i < 13; i++) s_busy[i] += s_extra24[i];

    pick_best_channels(best);
    ESP_LOGI(TAG, "scan done, most idle: %d, %d, %d", best[0], best[1], best[2]);

    channel_scan_done_fn cb = s_done_cb;
    void *ctx = s_done_ctx;
    g_channel_scan_active = 0;
    s_done_cb = NULL;
    s_done_ctx = NULL;
    if (cb) cb(best, ctx);

    vTaskDelete(NULL);
}

esp_err_t channel_scan_start(channel_scan_done_fn cb, void *ctx)
{
    portENTER_CRITICAL(&s_scan_lock);
    if (g_channel_scan_active) {
        portEXIT_CRITICAL(&s_scan_lock);
        return ESP_ERR_INVALID_STATE;
    }
    g_channel_scan_active = 1;
    s_done_cb = cb;
    s_done_ctx = ctx;
    portEXIT_CRITICAL(&s_scan_lock);

    /* Low priority: the WiFi/BT/15.4 driver tasks that run the RX callbacks
     * must always be able to preempt this task while it sleeps. BT stack
     * init inside the phase needs a deeper stack. */
    if (xTaskCreate(scan_task, "chan_scan", 8192, NULL, 2, NULL) != pdPASS) {
        g_channel_scan_active = 0;
        s_done_cb = NULL;
        s_done_ctx = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}
