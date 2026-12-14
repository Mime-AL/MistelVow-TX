#ifndef AT_CMD_H
#define AT_CMD_H

#include "nvs_storage.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Callback used by AT+TEST / AT+SENDPWR / AT config-set commands to send
 * one broadcast frame of the requested kind. gro/flash select the variant:
 *   gro=1, flash=0 : AT+TEST — strobe (trigger flash) WITH parameters (19B)
 *   gro=1, flash=1 : AT+SENDPWR / AT+LAMP= / AT+PRELOAD= / AT+CHPWR= /
 *                   AT+CHSTAT= — non-strobe config transfer WITH parameters (19B)
 * (The ISR-trigger frame gro=0/flash=0 is pre-computed and cached by main;
 * it is not sent through this callback.)
 * The callback builds the frame from the current cfg in task context
 * (HMAC is fine there); on success it also increments the counter and
 * rebuilds the ISR frame cache. Returns frame length sent (>0) or <=0
 * on error / while a scan is running. */
typedef int (*at_broadcast_fn)(uint8_t gro, uint8_t flash);

/* Callback invoked (in AT task context, outside any lock) whenever a
 * config parameter has been changed — used to rebuild the ISR frame cache. */
typedef void (*at_cfg_changed_fn)(void);

/* Callback invoked (in AT task context, outside any lock) after AT+RADIO=
 * accepted a new (freq, channel): applies the new WiFi channel immediately
 * (esp_wifi_set_channel + ESPNOW peer channel update). Returns ESP_OK on
 * success. */
typedef esp_err_t (*at_channel_update_fn)(uint8_t ch);

/* Register the broadcast sender (called from main after espnow init) */
void at_cmd_set_broadcast_sender(at_broadcast_fn fn);

/* Register the config-changed callback (called from main) */
void at_cmd_set_cfg_changed_cb(at_cfg_changed_fn fn);

/* Register the channel-update callback (called from main) */
void at_cmd_set_channel_updater(at_channel_update_fn fn);

/* Start the AT command task on the external UART1 port
 * (IO3 = TX, IO4 = RX, 115200 8N1). The ESP32 is the slave: it sends no
 * AT-style text replies, only HMI control commands (xxx.val=.. / xxx.txt="..")
 * per docs/ATProtocol.md, each terminated by 0xFF 0xFF 0xFF.
 * UART0 console stays as the debug terminal; everything sent/received on
 * UART1 is mirrored there as strings via ESP_LOG.
 * cfg points to the global runtime config — AT commands modify it in RAM only;
 * NVS is NOT written here (persisted on shutdown via nvs_storage_save_all).
 * lock is a portMUX_TYPE spinlock protecting cfg against the ISR broadcast path. */
void at_cmd_start(device_cfg_t *cfg, portMUX_TYPE *lock);

#ifdef __cplusplus
}
#endif

#endif /* AT_CMD_H */
