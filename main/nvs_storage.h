#ifndef NVS_STORAGE_H
#define NVS_STORAGE_H

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NVS namespace and keys */
#define NVS_NAMESPACE       "mistelvow"
#define NVS_KEY_PSK         "psk"
#define NVS_KEY_EPOCH       "epoch"

/* PSK length in bytes — used as HMAC-SHA256 key (256-bit) */
#define PSK_LEN             32

/* Open the NVS namespace (handle kept internally for later read/write) */
esp_err_t nvs_storage_init(void);

/* Read PSK from NVS. If not present, write default_psk and return ESP_OK.
 * psk buffer must be at least PSK_LEN bytes. */
esp_err_t nvs_storage_get_psk(uint8_t psk[PSK_LEN], const uint8_t default_psk[PSK_LEN]);

/* Write (update) PSK to NVS and commit */
esp_err_t nvs_storage_set_psk(const uint8_t psk[PSK_LEN]);

/* Read epoch from NVS. If not present, initialise to 0 and return ESP_OK. */
esp_err_t nvs_storage_get_epoch(uint32_t *epoch);

/* Write epoch to NVS and commit */
esp_err_t nvs_storage_set_epoch(uint32_t epoch);

/* Convenience: increment epoch by 1, persist, and return the new value */
esp_err_t nvs_storage_increment_epoch(uint32_t *new_epoch);

#ifdef __cplusplus
}
#endif

#endif /* NVS_STORAGE_H */
