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
#define NVS_KEY_PSK         "psk"       /* blob, PSK_LEN bytes (Base62 string) */
#define NVS_KEY_EPOCH       "epoch"     /* u32 */
#define NVS_KEY_COUNTER     "counter"   /* u8 */
#define NVS_KEY_DEVID       "devid"     /* u8, 0-15 */
#define NVS_KEY_FREQ        "freq"      /* u8, 24 or 5 */
#define NVS_KEY_WIFI_CH     "wich"      /* u8, wifi channel number */
#define NVS_KEY_GRO         "gro"       /* u8, 0/1 — whether to include power levels */
#define NVS_KEY_CHCFG       "chcfg"     /* blob, 5 x ch_cfg_t */
#define NVS_KEY_PRESET_BASE "pre"       /* pre0..pre4: 5 preset slots (slot 1-5), each blob 5 x ch_cfg_t */

/* PSK length — 20 Base62 characters, used directly as HMAC-SHA256 key */
#define PSK_LEN             20

#define NUM_CHANNELS        5           /* CH A-E */
#define NUM_PRESETS         5           /* preset slots 1-5 */

/* Per-channel configuration: on/off + power level + lamp (modelling light).
 * lamp is NOT persisted to NVS — every boot all lamps default to off. */
typedef struct {
    uint8_t onoff;                      /* 0 or 1 */
    uint8_t coarse;                     /* coarse power level, 0-9 (low 5 bit of the per-channel byte) */
    uint8_t fine;                       /* fine power level, 0-2 (high 2 bit of the per-channel byte) */
    uint8_t lamp;                       /* modelling lamp on/off: 1=on, 0=off (RAM only, not persisted) */
} ch_cfg_t;

/* All device configuration kept in RAM at runtime.
 * Loaded from NVS at boot, saved back to NVS only on shutdown. */
typedef struct {
    uint8_t  psk[PSK_LEN];              /* 20-byte Base62 PSK (HMAC key) */
    uint32_t epoch;                     /* epoch counter */
    uint8_t  counter;                   /* 8-bit broadcast counter */
    uint8_t  devid;                     /* device ID, 0-15 */
    uint8_t  freq;                      /* working frequency: 24 or 5 (GHz) */
    uint8_t  wifi_ch;                   /* wifi channel number */
    uint8_t  gro;                       /* 0/1: include power levels in broadcast payload */
    uint8_t  flash;                     /* flash bit in frame: 0 = trigger flash (normal), 1 = no flash (config transfer) */
    ch_cfg_t ch[NUM_CHANNELS];          /* per-channel (A-E) on/off + power + lamp */
} device_cfg_t;

/* Load all config from NVS into cfg. On first boot (keys missing),
 * defaults are written to NVS and cfg is filled with defaults.
 * default_psk is used only for the PSK default. */
esp_err_t nvs_storage_load_all(device_cfg_t *cfg, const uint8_t default_psk[PSK_LEN]);

/* Save all config from cfg to NVS (call on shutdown).
 * Each key is written and committed. */
esp_err_t nvs_storage_save_all(const device_cfg_t *cfg);

/* Open the NVS namespace (handle kept internally) */
esp_err_t nvs_storage_init(void);

/* --- Generic helpers --- */
esp_err_t nvs_storage_get_u8(const char *key, uint8_t *val, uint8_t def);
esp_err_t nvs_storage_set_u8(const char *key, uint8_t val);
esp_err_t nvs_storage_get_u32(const char *key, uint32_t *val, uint32_t def);
esp_err_t nvs_storage_set_u32(const char *key, uint32_t val);
esp_err_t nvs_storage_get_blob(const char *key, void *buf, size_t *len, const void *def, size_t def_len);
esp_err_t nvs_storage_set_blob(const char *key, const void *buf, size_t len);

/* --- PSK --- */
esp_err_t nvs_storage_get_psk(uint8_t psk[PSK_LEN], const uint8_t default_psk[PSK_LEN]);
esp_err_t nvs_storage_set_psk(const uint8_t psk[PSK_LEN]);

/* --- Epoch --- */
esp_err_t nvs_storage_get_epoch(uint32_t *epoch);
esp_err_t nvs_storage_set_epoch(uint32_t epoch);
esp_err_t nvs_storage_increment_epoch(uint32_t *new_epoch);

/* --- Counter (8-bit, wraps at 255) --- */
esp_err_t nvs_storage_get_counter(uint8_t *counter);
esp_err_t nvs_storage_set_counter(uint8_t counter);
esp_err_t nvs_storage_increment_counter(uint8_t *new_counter);

/* --- Channel config array (5 x ch_cfg_t) --- */
esp_err_t nvs_storage_get_chcfg(ch_cfg_t cfg[NUM_CHANNELS]);
esp_err_t nvs_storage_set_chcfg(const ch_cfg_t cfg[NUM_CHANNELS]);

/* --- Presets (5 slots, slot = 1..5, NVS key "pre0".."pre4") ---
 * Each preset stores ch_cfg_t[5] (onoff + coarse + fine per channel A-E).
 * lamp is NOT persisted in presets (cleared on write, zero on default). */
esp_err_t nvs_storage_get_preset(uint8_t slot, ch_cfg_t cfg[NUM_CHANNELS]);
esp_err_t nvs_storage_set_preset(uint8_t slot, const ch_cfg_t cfg[NUM_CHANNELS]);

#ifdef __cplusplus
}
#endif

#endif /* NVS_STORAGE_H */
