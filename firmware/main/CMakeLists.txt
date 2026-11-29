idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash fermax_io net transit ui ambient ha_mqtt ota)
