idf_component_register(
    SRCS "src/ambient_calc.c" "src/ambient_adapt.c" "src/veml7700.c" "src/chip_temp.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c
    PRIV_REQUIRES log freertos esp_driver_tsens)
