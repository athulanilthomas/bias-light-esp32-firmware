#include "http_api.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "effects.h"
#include "ota_mgr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_server.h"
#include "esp_log.h"

static const char *TAG = "http_api";

#define MAX_BODY_LEN 256
#define OTA_MAX_RECV_TIMEOUTS 3
#define MIN(a, b) (((a) < (b)) ? (a) : (b))

extern const char index_html_gz_start[] asm("_binary_index_html_gz_start");
extern const char index_html_gz_end[] asm("_binary_index_html_gz_end");

static esp_err_t send_json(httpd_req_t *req, const char *status, const char *body)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *msg)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"error\":\"%s\"}", msg);
    return send_json(req, status, buf);
}

static esp_err_t send_state(httpd_req_t *req)
{
    light_state_t s;
    char buf[128];
    effects_get_state(&s);
    snprintf(buf, sizeof(buf), "{\"on\":%s,\"mode\":\"%s\",\"color\":[%u,%u,%u],\"brightness\":%u}",
             s.on ? "true" : "false", effects_mode_name(s.mode), s.r, s.g, s.b, s.brightness);
    return send_json(req, "200 OK", buf);
}

/* Clamp any JSON number (including inf/NaN) into 0..max. */
static uint8_t clamp_num(double v, uint8_t max)
{
    if (!(v > 0)) {
        return 0;
    }
    if (v >= max) {
        return max;
    }
    return (uint8_t)lround(v);
}

/* Returns NULL on success, otherwise a static error message. */
static const char *parse_patch(const cJSON *root, light_patch_t *p)
{
    memset(p, 0, sizeof(*p));
    if (!cJSON_IsObject(root)) {
        return "body must be a JSON object";
    }

    const cJSON *on = cJSON_GetObjectItemCaseSensitive(root, "on");
    if (on) {
        if (!cJSON_IsBool(on)) {
            return "on must be boolean";
        }
        p->has_on = true;
        p->on = cJSON_IsTrue(on);
    }

    const cJSON *mode = cJSON_GetObjectItemCaseSensitive(root, "mode");
    if (mode) {
        if (!cJSON_IsString(mode) || !effects_mode_from_name(mode->valuestring, &p->mode)) {
            return "unknown mode";
        }
        p->has_mode = true;
    }

    const cJSON *color = cJSON_GetObjectItemCaseSensitive(root, "color");
    if (color) {
        if (!cJSON_IsArray(color) || cJSON_GetArraySize(color) != 3) {
            return "color must be [r,g,b]";
        }
        uint8_t c[3];
        for (int i = 0; i < 3; i++) {
            const cJSON *v = cJSON_GetArrayItem(color, i);
            if (!cJSON_IsNumber(v)) {
                return "color components must be numbers";
            }
            c[i] = clamp_num(v->valuedouble, 255);
        }
        p->has_color = true;
        p->r = c[0];
        p->g = c[1];
        p->b = c[2];
    }

    const cJSON *br = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (br) {
        if (!cJSON_IsNumber(br)) {
            return "brightness must be a number";
        }
        p->has_brightness = true;
        p->brightness = clamp_num(br->valuedouble, 100);
    }
    return NULL;
}

static esp_err_t index_get(httpd_req_t *req)
{
    const size_t len = index_html_gz_end - index_html_gz_start;
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, (const char *)index_html_gz_start, len);
}

static esp_err_t favicon_get(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t state_get(httpd_req_t *req) { return send_state(req); }

static esp_err_t state_post(httpd_req_t *req)
{
    size_t len = req->content_len;
    if (len == 0) {
        return send_error(req, "400 Bad Request", "empty body");
    }
    if (len > MAX_BODY_LEN) {
        return send_error(req, "413 Payload Too Large", "body too large");
    }

    char buf[MAX_BODY_LEN];
    size_t got = 0;
    while (got < len) {
        int n = httpd_req_recv(req, buf + got, len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            return ESP_FAIL;
        }
        got += n;
    }

    cJSON *root = cJSON_ParseWithLength(buf, len);
    if (!root) {
        return send_error(req, "400 Bad Request", "invalid JSON");
    }
    light_patch_t patch;
    const char *err = parse_patch(root, &patch);
    cJSON_Delete(root);
    if (err) {
        return send_error(req, "400 Bad Request", err);
    }

    effects_apply_patch(&patch);
    return send_state(req);
}

static esp_err_t send_ota_error(httpd_req_t *req, const char *status, const char *msg)
{
    httpd_resp_set_hdr(req, "Connection", "close");
    send_error(req, status, msg);
    return ESP_FAIL;
}

static esp_err_t ota_update_post(httpd_req_t *req)
{
    char buf[256];

    int ret;
    size_t remaining = req->content_len;
    unsigned recv_timeouts = 0;

    if (remaining == 0) {
        return send_ota_error(req, "400 Bad Request", "Firmware body is empty");
    }

    esp_err_t err = ota_mgr_begin(remaining);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to begin OTA upload: %s", esp_err_to_name(err));
        if (err == ESP_ERR_INVALID_ARG) {
            return send_ota_error(req, "400 Bad Request", "Invalid firmware size");
        }
        if (err == ESP_ERR_INVALID_SIZE) {
            return send_ota_error(req, "413 Payload Too Large",
                                  "Firmware exceeds OTA partition size");
        }
        if (err == ESP_ERR_INVALID_STATE) {
            return send_ota_error(req, "409 Conflict", "Update active or reboot pending");
        }
        return send_ota_error(req, "500 Internal Server Error", "Could not start firmware update");
    }

    while (remaining > 0) {
        if ((ret = httpd_req_recv(req, buf, MIN(remaining, sizeof(buf)))) <= 0) {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                if (++recv_timeouts < OTA_MAX_RECV_TIMEOUTS) {
                    continue;
                }
                ota_mgr_abort();
                return send_ota_error(req, "408 Request Timeout", "Firmware upload timed out");
            }
            ota_mgr_abort();
            return send_ota_error(req, "400 Bad Request", "Firmware upload was interrupted");
        }
        recv_timeouts = 0;

        err = ota_mgr_write(buf, (size_t)ret);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to write OTA data: %s", esp_err_to_name(err));
            ota_mgr_abort();
            return send_ota_error(req, "500 Internal Server Error", "Firmware write failed");
        }

        remaining -= ret;
    }

    if (ota_mgr_finish() != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "Firmware finalization failed");
    }

    esp_err_t response_err = send_json(req, "200 OK", "{\"status\":\"rebooting\"}");

    BaseType_t result = xTaskCreate(ota_mgr_reboot, "ota_reboot", 2048, NULL, 5, NULL);

    if (result != pdPASS) {
        ESP_LOGE(TAG, "Failed to create reboot task; manual reboot required");
    }

    return response_err;
}

esp_err_t http_api_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    cfg.max_open_sockets = 5;
    cfg.lru_purge_enable = true;
    cfg.keep_alive_enable = true;

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = index_get},
        {.uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get},
        {.uri = "/api/state", .method = HTTP_GET, .handler = state_get},
        {.uri = "/api/state", .method = HTTP_POST, .handler = state_post},
        {.uri = "/api/ota/update", .method = HTTP_POST, .handler = ota_update_post},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &uris[i]));
    }
    ESP_LOGI(TAG, "HTTP server listening on port %d", cfg.server_port);
    return ESP_OK;
}
