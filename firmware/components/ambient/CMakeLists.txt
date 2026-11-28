idf_component_register(
    SRCS "src/ambient_calc.c" "src/veml7700.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c
    PRIV_REQUIRES log freertos)
