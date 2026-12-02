idf_component_register(
    SRCS "ota_mgr.c"
    INCLUDE_DIRS "include"
    REQUIRES app_update esp_https_ota esp_http_client nvs_flash esp_wifi
    PRIV_REQUIRES nvs_flash log freertos
)
