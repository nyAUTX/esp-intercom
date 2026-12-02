#include <math.h>
#include "ambient_calc.h"

// Resolution (lx/count) at gain x2, 800 ms per the current Vishay datasheet; scales with
// 800/IT and 2/gain.
#define VEML_MAX_RES 0.0042f

// ALS_CONF bits: gain [12:11] (00 x1, 01 x2, 10 x1/8, 11 x1/4), IT [9:6] (0000 = 100 ms),
// persistence [5:4], INT_EN bit 1, SD bit 0 (0 = on).
#define VEML_GAIN_X2      (0x1u << 11)
#define VEML_GAIN_X1_8    (0x2u << 11)
#define VEML_IT_100MS     (0x0u << 6)

uint16_t veml7700_conf(veml_mode_t mode)
{
    return (uint16_t)((mode == VEML_MODE_HIGH ? VEML_GAIN_X2 : VEML_GAIN_X1_8) | VEML_IT_100MS);
}

float veml7700_lux(uint16_t raw, veml_mode_t mode)
{
    // 100 ms integration: factor 8; gain x2: factor 1, gain x1/8: factor 16.
    const float res = VEML_MAX_RES * 8.0f * (mode == VEML_MODE_HIGH ? 1.0f : 16.0f);
    float lux = raw * res;
    if (mode == VEML_MODE_LOW && lux > 1000.0f) {
        // Non-linearity correction for low gain (Vishay application note "Designing the VEML7700").
        lux = 6.0135e-13f * lux * lux * lux * lux - 9.3924e-9f * lux * lux * lux + 8.1488e-5f * lux * lux +
              1.0023f * lux;
    }
    return lux;
}

veml_mode_t veml7700_next_mode(veml_mode_t mode, uint16_t raw)
{
    if (mode == VEML_MODE_HIGH && raw > 60000) {
        return VEML_MODE_LOW;   // near saturation (~2000 lx)
    }
    if (mode == VEML_MODE_LOW && raw < 3000) {
        return VEML_MODE_HIGH;  // < ~1600 lx: back to fine resolution
    }
    return mode;
}

// Curve points (lux -> percent), interpolated linearly over log10(lux + 1).
static const struct {
    float lux;
    float pct;
} CURVE[] = {
    { 0, 1 }, { 2, 3 }, { 10, 8 }, { 50, 20 }, { 200, 40 }, { 1000, 70 }, { 3000, 100 },
};
#define CURVE_N (sizeof(CURVE) / sizeof(CURVE[0]))

float ambient_curve_pct(float lux)
{
    if (lux <= CURVE[0].lux) {
        return CURVE[0].pct;
    }
    if (lux >= CURVE[CURVE_N - 1].lux) {
        return CURVE[CURVE_N - 1].pct;
    }
    const float x = log10f(lux + 1.0f);
    for (unsigned i = 1; i < CURVE_N; i++) {
        if (lux <= CURVE[i].lux) {
            const float x0 = log10f(CURVE[i - 1].lux + 1.0f);
            const float x1 = log10f(CURVE[i].lux + 1.0f);
            const float t = (x - x0) / (x1 - x0);
            return CURVE[i - 1].pct + t * (CURVE[i].pct - CURVE[i - 1].pct);
        }
    }
    return 100.0f;
}

int ambient_brightness_for_lux(float lux)
{
    return (int)lroundf(ambient_curve_pct(lux));
}

int ambient_brightness_step(int current, int target, int max_step)
{
    if (target > current + max_step) {
        return current + max_step;
    }
    if (target < current - max_step) {
        return current - max_step;
    }
    return target;
}
