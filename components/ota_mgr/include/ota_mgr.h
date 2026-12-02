#pragma once

#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Select the inactive OTA app partition and start an upload of image_size bytes.
 *
 * @return ESP_OK on success; ESP_ERR_INVALID_ARG for zero size;
 *         ESP_ERR_INVALID_SIZE if the image exceeds the target partition;
 *         ESP_ERR_NOT_FOUND if no safe OTA target exists;
 */
esp_err_t ota_mgr_begin(size_t image_size);

/**
 * Synchronously write a chunk, in order, to the active upload.
 *
 * @return ESP_OK on success; ESP_ERR_INVALID_STATE if no upload is active;
 *         ESP_ERR_INVALID_ARG for NULL data or zero length;
 *         ESP_ERR_INVALID_SIZE if the chunk exceeds the remaining bytes;
 */
esp_err_t ota_mgr_write(const void *data, size_t length);

/**
 * Validate the complete image and select its partition for the next boot.
 *
 *
 * @return ESP_OK if the image is ready for reboot;
 *         ESP_ERR_INVALID_STATE if no upload is active;
 *         ESP_ERR_INVALID_SIZE if fewer bytes than promised were written;
 */
esp_err_t ota_mgr_finish(void);

/**
 * Cancel an active upload and release its resources without selecting it.
 *
 * @return ESP_OK if cancelled or already idle; ESP_ERR_INVALID_STATE after a
 *         successful finish (abort cannot undo boot selection); otherwise the
 *         ESP-IDF abort error. After cancelling, a fresh begin is allowed.
 */
esp_err_t ota_mgr_abort(void);

/**
 * FreeRTOS task entry point: wait approximately two seconds, then reboot.
 *
 * @param pvParameters Unused task argument.
 */
void ota_mgr_reboot(void *pvParameters);

#ifdef __cplusplus
}
#endif
