idf_component_register(
    SRCS "ha_mqtt.c" "ha_button.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES mqtt nvs_flash esp_app_format esp_hw_support log freertos)
