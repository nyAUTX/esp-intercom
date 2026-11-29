idf_component_register(
    SRCS
        "src/board.c"
        "src/board_config.c"
        "src/vienna_time.c"
        "src/transit_parse.c"
        "src/transit_fetch.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES json esp_http_client mbedtls esp_timer net log freertos heap)
