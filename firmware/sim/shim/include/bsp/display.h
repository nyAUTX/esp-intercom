#pragma once
// Waveshare BSP display functions the UI uses (shim/board_shim.c).
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/** Recursive lock around LVGL; the simulator's main loop holds it while LVGL runs. */
bool bsp_display_lock(uint32_t timeout_ms);
void bsp_display_unlock(void);
esp_err_t bsp_display_brightness_set(int brightness_percent);
