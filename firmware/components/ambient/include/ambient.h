#pragma once
// Ambient light sensor (Adafruit VEML7700 breakout, I2C 0x10) on the board's I2C bus.

#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"
#include "ambient_calc.h"

/**
 * Probe the VEML7700 on the given bus and start reading it once per second.
 * Returns ESP_ERR_NOT_FOUND if no sensor answers - the rest of the firmware keeps working.
 */
esp_err_t ambient_start(i2c_master_bus_handle_t bus);

/** True if the sensor was found at start-up. */
bool ambient_present(void);

/** Last measured illuminance in lux, or a negative value if unavailable. */
float ambient_lux(void);

/**
 * Read the ESP32-P4's internal temperature sensor (the chip, not the room). Thread-safe;
 * installs the driver on first use. False if unavailable.
 */
bool ambient_chip_temp(float *celsius);
