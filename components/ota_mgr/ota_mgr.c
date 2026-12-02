#include "ota_mgr.h"

#include "esp_ota_ops.h"
#include "esp_flash_partitions.h"
#include "esp_partition.h"
#include "esp_log.h"
#include "esp_system.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ota_mgr";

typedef struct {
    esp_ota_handle_t handle;
    const esp_partition_t *partition;
    size_t expected_size;
    size_t written_bytes;
    bool pending_reboot;
} ota_mgr_context_t;

static ota_mgr_context_t s_ota = {0};

static inline void reset_context(void)
{
    s_ota.expected_size = 0;
    s_ota.written_bytes = 0;
    s_ota.handle = 0;
    s_ota.partition = NULL;
}

esp_err_t ota_mgr_begin(size_t image_size)
{
    if (s_ota.handle != 0 || s_ota.pending_reboot) {
        return ESP_ERR_INVALID_STATE;
    }

    if (image_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    s_ota.partition = esp_ota_get_next_update_partition(NULL);

    if (s_ota.partition == NULL) {
        ESP_LOGE(TAG, "No valid OTA update partition found");
        return ESP_ERR_NOT_FOUND;
    }

    if (image_size > s_ota.partition->size) {
        ESP_LOGE(TAG, "Firmware too large for partition");
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t err = ESP_OK;

    err = esp_ota_begin(s_ota.partition, OTA_WITH_SEQUENTIAL_WRITES, &s_ota.handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to begin update: %s", esp_err_to_name(err));
        ota_mgr_abort();
        return err;
    }

    s_ota.expected_size = image_size;
    s_ota.written_bytes = 0;

    return err;
}

esp_err_t ota_mgr_write(const void *data, size_t length)
{
    if (s_ota.handle == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    if (data == NULL || length == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (length > s_ota.expected_size - s_ota.written_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t err = esp_ota_write(s_ota.handle, data, length);

    if (err == ESP_OK) {
        s_ota.written_bytes += length;
    }

    return err;
}

esp_err_t ota_mgr_finish(void)
{
    if (s_ota.handle == 0) {
        ota_mgr_abort();
        return ESP_ERR_INVALID_STATE;
    }

    if (s_ota.expected_size != s_ota.written_bytes) {
        ota_mgr_abort();
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t err = esp_ota_end(s_ota.handle);
    s_ota.handle = 0; // esp_ota_end consumes the handle, even on failure.

    if (err != ESP_OK) {
        ota_mgr_abort();
        ESP_LOGE(TAG, "OTA image validation failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_ota_set_boot_partition(s_ota.partition);

    if (err != ESP_OK) {
        ota_mgr_abort();
        ESP_LOGE(TAG, "Failed to select boot partition: %s", esp_err_to_name(err));
        return err;
    }

    reset_context();
    s_ota.pending_reboot = true;

    ESP_LOGI(TAG, "OTA update complete; reboot required");
    return ESP_OK;
}

esp_err_t ota_mgr_abort(void)
{
    esp_err_t err = ESP_OK;

    if (s_ota.pending_reboot) {
        return ESP_ERR_INVALID_STATE;
    }

    if (s_ota.handle) {
        err = esp_ota_abort(s_ota.handle);
    }

    reset_context();

    return err;
}

void ota_mgr_reboot(void *pvParameters)
{
    (void)pvParameters;
    const TickType_t xDelay = pdMS_TO_TICKS(2000);

    vTaskDelay(xDelay);
    esp_restart();
}
