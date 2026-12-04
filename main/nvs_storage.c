#include "nvs_storage.h"
#include "nvs.h"
#include "esp_log.h"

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

esp_err_t nvs_storage_get_psk(uint8_t psk[PSK_LEN], const uint8_t default_psk[PSK_LEN])
{
    size_t len = PSK_LEN;
    esp_err_t ret = nvs_get_blob(s_handle, NVS_KEY_PSK, psk, &len);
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
        ESP_LOGE(TAG, "PSK size mismatch: expected %d, got %d", PSK_LEN, (int)len);
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

esp_err_t nvs_storage_set_psk(const uint8_t psk[PSK_LEN])
{
    esp_err_t ret = nvs_set_blob(s_handle, NVS_KEY_PSK, psk, PSK_LEN);
    if (ret == ESP_OK) {
        ret = nvs_commit(s_handle);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "set_psk failed: %s", esp_err_to_name(ret));
    } else {
        ESP_LOGI(TAG, "PSK updated in NVS");
    }
    return ret;
}

esp_err_t nvs_storage_get_epoch(uint32_t *epoch)
{
    esp_err_t ret = nvs_get_u32(s_handle, NVS_KEY_EPOCH, epoch);
    if (ret == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "epoch not found in NVS, initialising to 0");
        *epoch = 0;
        return nvs_storage_set_epoch(0);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "get_epoch failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t nvs_storage_set_epoch(uint32_t epoch)
{
    esp_err_t ret = nvs_set_u32(s_handle, NVS_KEY_EPOCH, epoch);
    if (ret == ESP_OK) {
        ret = nvs_commit(s_handle);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "set_epoch failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t nvs_storage_increment_epoch(uint32_t *new_epoch)
{
    uint32_t cur = 0;
    esp_err_t ret = nvs_storage_get_epoch(&cur);
    if (ret != ESP_OK) {
        return ret;
    }
    cur++;
    ret = nvs_storage_set_epoch(cur);
    if (ret == ESP_OK && new_epoch != NULL) {
        *new_epoch = cur;
    }
    ESP_LOGI(TAG, "epoch incremented to %lu", (unsigned long)cur);
    return ret;
}
