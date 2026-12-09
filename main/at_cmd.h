#ifndef AT_CMD_H
#define AT_CMD_H

#include "nvs_storage.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Callback used by AT+TEST to send one broadcast frame.
 * Sends the pre-built frame cache; no locking needed inside.
 * Returns frame length sent (>0) or <=0 on error. */
typedef int (*at_test_send_fn)(void);

/* Callback invoked (in AT task context, outside any lock) whenever a
 * config parameter has been changed — used to rebuild the frame cache. */
typedef void (*at_cfg_changed_fn)(void);

/* Register the test-frame sender (called from main after espnow init) */
void at_cmd_set_test_sender(at_test_send_fn fn);

/* Register the config-changed callback (called from main) */
void at_cmd_set_cfg_changed_cb(at_cfg_changed_fn fn);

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
