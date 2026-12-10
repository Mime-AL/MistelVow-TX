#include "nvs_storage.h"
#include "nvs.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "nvs_storage";
static nvs_handle_t s_handle = 0;
static bool s_opened = false;

esp_err_t nvs_storage_init(void)
{
    if (s_opened) {
        return ESP_OK;
    }
    esp_err_t ret = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &s_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open('%s') failed: %s", NVS_NAMESPACE, esp_err_to_name(ret));
        return ret;
    }
    s_opened = true;
    ESP_LOGI(TAG, "NVS namespace '%s' opened", NVS_NAMESPACE);
    return ESP_OK;
}

/* ---------- generic helpers ---------- */

esp_err_t nvs_storage_get_u8(const char *key, uint8_t *val, uint8_t def)
{
    esp_err_t ret = nvs_get_u8(s_handle, key, val);
    if (ret == ESP_ERR_NVS_NOT_FOUND) {
        *val = def;
        return nvs_storage_set_u8(key, def);
    }
    return ret;
}

esp_err_t nvs_storage_set_u8(const char *key, uint8_t val)
{
    esp_err_t ret = nvs_set_u8(s_handle, key, val);
    if (ret == ESP_OK) ret = nvs_commit(s_handle);
    return ret;
}

esp_err_t nvs_storage_get_u32(const char *key, uint32_t *val, uint32_t def)
{
    esp_err_t ret = nvs_get_u32(s_handle, key, val);
    if (ret == ESP_ERR_NVS_NOT_FOUND) {
        *val = def;
        return nvs_storage_set_u32(key, def);
    }
    return ret;
}

esp_err_t nvs_storage_set_u32(const char *key, uint32_t val)
{
    esp_err_t ret = nvs_set_u32(s_handle, key, val);
    if (ret == ESP_OK) ret = nvs_commit(s_handle);
    return ret;
}

esp_err_t nvs_storage_get_blob(const char *key, void *buf, size_t *len, const void *def, size_t def_len)
{
    esp_err_t ret = nvs_get_blob(s_handle, key, buf, len);
    if (ret == ESP_ERR_NVS_NOT_FOUND) {
        if (def != NULL && def_len <= *len) {
            memcpy(buf, def, def_len);
            *len = def_len;
        }
        return nvs_storage_set_blob(key, buf, *len);
    }
    return ret;
}

esp_err_t nvs_storage_set_blob(const char *key, const void *buf, size_t len)
{
    esp_err_t ret = nvs_set_blob(s_handle, key, buf, len);
    if (ret == ESP_OK) ret = nvs_commit(s_handle);
    return ret;
}

/* ---------- PSK ---------- */

esp_err_t nvs_storage_get_psk(uint8_t psk[PSK_LEN], const uint8_t default_psk[PSK_LEN])
{
    /* Query the stored blob size first (out_value=NULL): reading with a
     * buffer smaller than the stored blob returns ESP_ERR_NVS_INVALID_LENGTH.
     * That happens when an older firmware wrote the PSK with a different
     * PSK_LEN — such stale entries are discarded and the default restored. */
    size_t len = 0;
    esp_err_t ret = nvs_get_blob(s_handle, NVS_KEY_PSK, NULL, &len);
    if (ret == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "PSK not found in NVS, writing default");
        memcpy(psk, default_psk, PSK_LEN);
        return nvs_storage_set_psk(psk);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "get_psk failed: %s", esp_err_to_name(ret));
        return ret;
    }
    if (len != PSK_LEN) {
        ESP_LOGW(TAG, "PSK size mismatch: expected %d, got %d — restoring default",
                 PSK_LEN, (int)len);
        memcpy(psk, default_psk, PSK_LEN);
        return nvs_storage_set_psk(psk);
    }
    return nvs_get_blob(s_handle, NVS_KEY_PSK, psk, &len);
}

esp_err_t nvs_storage_set_psk(const uint8_t psk[PSK_LEN])
{
    esp_err_t ret = nvs_set_blob(s_handle, NVS_KEY_PSK, psk, PSK_LEN);
    if (ret == ESP_OK) ret = nvs_commit(s_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "set_psk failed: %s", esp_err_to_name(ret));
    } else {
        ESP_LOGI(TAG, "PSK updated in NVS");
    }
    return ret;
}

/* ---------- epoch ---------- */

esp_err_t nvs_storage_get_epoch(uint32_t *epoch)
{
    return nvs_storage_get_u32(NVS_KEY_EPOCH, epoch, 0);
}

esp_err_t nvs_storage_set_epoch(uint32_t epoch)
{
    return nvs_storage_set_u32(NVS_KEY_EPOCH, epoch);
}

esp_err_t nvs_storage_increment_epoch(uint32_t *new_epoch)
{
    uint32_t cur = 0;
    esp_err_t ret = nvs_storage_get_epoch(&cur);
    if (ret != ESP_OK) return ret;
    cur++;
    ret = nvs_storage_set_epoch(cur);
    if (ret == ESP_OK && new_epoch) *new_epoch = cur;
    ESP_LOGI(TAG, "epoch incremented to %lu", (unsigned long)cur);
    return ret;
}

/* ---------- counter ---------- */

esp_err_t nvs_storage_get_counter(uint8_t *counter)
{
    return nvs_storage_get_u8(NVS_KEY_COUNTER, counter, 0);
}

esp_err_t nvs_storage_set_counter(uint8_t counter)
{
    return nvs_storage_set_u8(NVS_KEY_COUNTER, counter);
}

esp_err_t nvs_storage_increment_counter(uint8_t *new_counter)
{
    uint8_t cur = 0;
    esp_err_t ret = nvs_storage_get_counter(&cur);
    if (ret != ESP_OK) return ret;
    cur = (uint8_t)(cur + 1);   /* wraps at 255 */
    ret = nvs_storage_set_counter(cur);
    if (ret == ESP_OK && new_counter) *new_counter = cur;
    return ret;
}

/* ---------- channel config ---------- */

esp_err_t nvs_storage_get_chcfg(ch_cfg_t cfg[NUM_CHANNELS])
{
    size_t len = sizeof(ch_cfg_t) * NUM_CHANNELS;
    /* default: all channels off, coarse=0, fine=0, lamp=0 */
    static const ch_cfg_t def[NUM_CHANNELS] = {{0,0,0,0},{0,0,0,0},{0,0,0,0},{0,0,0,0},{0,0,0,0}};
    esp_err_t ret = nvs_get_blob(s_handle, NVS_KEY_CHCFG, cfg, &len);
    if (ret == ESP_ERR_NVS_NOT_FOUND ||
        (ret == ESP_OK && len != sizeof(ch_cfg_t) * NUM_CHANNELS)) {
        /* missing, or stale layout from an older firmware (3-field ch_cfg_t):
         * restore defaults and persist them with the current layout */
        ESP_LOGW(TAG, "chcfg missing or stale size (%d), restoring defaults", (int)len);
        memcpy(cfg, def, sizeof(def));
        return nvs_storage_set_chcfg(cfg);
    }
    return ret;
}

esp_err_t nvs_storage_set_chcfg(const ch_cfg_t cfg[NUM_CHANNELS])
{
    /* lamp is RAM-only and must NOT be persisted: zero it in the copy we
     * write to NVS so a stale lamp value never survives a reboot. */
    ch_cfg_t tmp[NUM_CHANNELS];
    memcpy(tmp, cfg, sizeof(tmp));
    for (int i = 0; i < NUM_CHANNELS; i++) {
        tmp[i].lamp = 0;
    }
    return nvs_storage_set_blob(NVS_KEY_CHCFG, tmp, sizeof(tmp));
}

/* ---------- presets (5 slots: slot 1-5 -> NVS key "pre0".."pre4") ---------- */

esp_err_t nvs_storage_get_preset(uint8_t slot, ch_cfg_t cfg[NUM_CHANNELS])
{
    if (slot < 1 || slot > NUM_PRESETS) return ESP_ERR_INVALID_ARG;
    char key[8];
    snprintf(key, sizeof(key), NVS_KEY_PRESET_BASE "%d", slot - 1);
    size_t len = sizeof(ch_cfg_t) * NUM_CHANNELS;
    /* default: all channels off, coarse=0, fine=0, lamp=0 */
    static const ch_cfg_t def[NUM_CHANNELS] = {{0,0,0,0},{0,0,0,0},{0,0,0,0},{0,0,0,0},{0,0,0,0}};
    esp_err_t ret = nvs_get_blob(s_handle, key, cfg, &len);
    if (ret == ESP_ERR_NVS_NOT_FOUND ||
        (ret == ESP_OK && len != sizeof(ch_cfg_t) * NUM_CHANNELS)) {
        ESP_LOGW(TAG, "preset %d missing or stale size (%d), using defaults", slot, (int)len);
        memcpy(cfg, def, sizeof(def));
        return nvs_storage_set_preset(slot, cfg);
    }
    return ret;
}

esp_err_t nvs_storage_set_preset(uint8_t slot, const ch_cfg_t cfg[NUM_CHANNELS])
{
    if (slot < 1 || slot > NUM_PRESETS) return ESP_ERR_INVALID_ARG;
    char key[8];
    snprintf(key, sizeof(key), NVS_KEY_PRESET_BASE "%d", slot - 1);
    /* lamp is RAM-only: clear it in the persisted copy */
    ch_cfg_t tmp[NUM_CHANNELS];
    memcpy(tmp, cfg, sizeof(tmp));
    for (int i = 0; i < NUM_CHANNELS; i++) {
        tmp[i].lamp = 0;
    }
    return nvs_storage_set_blob(key, tmp, sizeof(tmp));
}

/* ---------- load / save all ---------- */

esp_err_t nvs_storage_load_all(device_cfg_t *cfg, const uint8_t default_psk[PSK_LEN])
{
    memset(cfg, 0, sizeof(*cfg));

    esp_err_t ret = nvs_storage_get_psk(cfg->psk, default_psk);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_get_epoch(&cfg->epoch);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_get_counter(&cfg->counter);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_get_u8(NVS_KEY_DEVID, &cfg->devid, 0);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_get_u8(NVS_KEY_FREQ, &cfg->freq, 24);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_get_u8(NVS_KEY_WIFI_CH, &cfg->wifi_ch, CONFIG_ESPNOW_CHANNEL);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_get_u8(NVS_KEY_GRO, &cfg->gro, 0);
    if (ret != ESP_OK) return ret;

    /* flash is RAM-only: trigger-flash (0) is the normal state, never
     * loaded from NVS. Config-transfer frames set it to 1 at runtime. */
    cfg->flash = 0;

    ret = nvs_storage_get_chcfg(cfg->ch);
    if (ret != ESP_OK) return ret;

    /* lamp is RAM-only: force all modelling lamps off at every boot */
    for (int i = 0; i < NUM_CHANNELS; i++) {
        cfg->ch[i].lamp = 0;
    }

    ESP_LOGI(TAG, "Config loaded: devid=%d epoch=%lu counter=%d freq=%d ch=%d gro=%d",
             cfg->devid, (unsigned long)cfg->epoch, cfg->counter,
             cfg->freq, cfg->wifi_ch, cfg->gro);
    return ESP_OK;
}

esp_err_t nvs_storage_save_all(const device_cfg_t *cfg)
{
    esp_err_t ret;

    ret = nvs_storage_set_psk(cfg->psk);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_set_epoch(cfg->epoch);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_set_counter(cfg->counter);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_set_u8(NVS_KEY_DEVID, cfg->devid);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_set_u8(NVS_KEY_FREQ, cfg->freq);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_set_u8(NVS_KEY_WIFI_CH, cfg->wifi_ch);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_set_u8(NVS_KEY_GRO, cfg->gro);
    if (ret != ESP_OK) return ret;

    ret = nvs_storage_set_chcfg(cfg->ch);
    if (ret != ESP_OK) return ret;

    ESP_LOGI(TAG, "All config saved to NVS");
    return ESP_OK;
}
