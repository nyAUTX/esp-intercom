idf_component_register(
    SRCS "ota.c" "ota_version.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES net nvs_flash app_update esp_https_ota esp_http_client esp_app_format mbedtls json esp_timer log freertos)
