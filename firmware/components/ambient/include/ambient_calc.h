#pragma once
// VEML7700 conversion and the ambient-light -> backlight curve. Pure C, host-testable.

#include <stdint.h>

typedef enum {
    VEML_MODE_HIGH,  // gain x2,   100 ms: 0.0336 lx/count, up to ~2200 lx (indoors, night)
    VEML_MODE_LOW,   // gain x1/8, 100 ms: 0.5376 lx/count, up to ~35000 lx (daylight)
} veml_mode_t;

/** ALS_CONF register value for a mode (sensor powered on, no interrupts). */
uint16_t veml7700_conf(veml_mode_t mode);

/** Convert a raw ALS reading to lux (incl. Vishay's non-linearity correction above 1000 lx). */
float veml7700_lux(uint16_t raw, veml_mode_t mode);

/** Auto-range with hysteresis: which mode to use for the next reading. */
veml_mode_t veml7700_next_mode(veml_mode_t mode, uint16_t raw);

/**
 * Backlight percentage (1..100) for an ambient light level. Interpolated on a log scale:
 * dark room ~1-3 %, living room ~20-40 %, bright daylight 100 %.
 */
int ambient_brightness_for_lux(float lux);

/** The same curve without rounding (percent). */
float ambient_curve_pct(float lux);

/** Move current towards target by at most max_step (smooth, no flicker). */
int ambient_brightness_step(int current, int target, int max_step);
