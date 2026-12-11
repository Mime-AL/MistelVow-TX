#ifndef CHANNEL_SCAN_H
#define CHANNEL_SCAN_H

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Number of channels probed by AT+SCAN: 2.4 GHz ch1-13 + the 9 non-DFS
 * 5 GHz channels from the ATProtocol.md table (22 total). */
#define SCAN_CH_COUNT       22

/* Per-channel 802.11 dwell time while scanning (ms), per ATProtocol.md §14.
 * The scan runs in three phases (see channel_scan.c): 802.11 promiscuous on
 * all 22 channels (SCAN_DWELL_MS each), then one BLE advertising scan, then
 * an 802.15.4 promiscuous pass over channels 11-26. BLE/802.15.4 hits are
 * RSSI-weighted and mapped onto 2.4 GHz WiFi channels before ranking. */
#define SCAN_DWELL_MS       500

/* Number of least-busy channels reported back */
#define SCAN_BEST_COUNT     3

/* Scan-done callback: best holds SCAN_BEST_COUNT channel numbers ordered by
 * idle-ness (most idle first). Invoked in the scan task context after the
 * radio has been restored to the original channel. */
typedef void (*channel_scan_done_fn)(const int best[SCAN_BEST_COUNT], void *ctx);

/* True while a scan is running. Read from the ISR broadcast path so triggers
 * are dropped while scanning; kept as a plain volatile byte so the check is
 * a single atomic load (ISR-safe, no lock, no function call into flash). */
extern volatile uint8_t g_channel_scan_active;

static inline bool channel_scan_is_active(void)
{
    return g_channel_scan_active != 0;
}

/* Start an asynchronous 802.11 channel scan. Returns ESP_OK and the scan
 * runs in its own task (cb fires when done), or ESP_ERR_INVALID_STATE if a
 * scan is already running, or ESP_FAIL if the scan task cannot be created.
 * While scanning, broadcasting must be paused by the caller's trigger path. */
esp_err_t channel_scan_start(channel_scan_done_fn cb, void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* CHANNEL_SCAN_H */
