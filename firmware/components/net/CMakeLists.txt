idf_component_register(
    SRCS "net.c" "http_date.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi esp_netif esp_event
    PRIV_REQUIRES log freertos nvs_flash esp_timer esp_http_client mbedtls)
