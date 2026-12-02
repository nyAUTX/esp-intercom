#include <math.h>
#include <string.h>
#include "ambient_adapt.h"
#include "ambient_calc.h"

#define HOLD_BAND   0.20f   // log10 units: factor 1.58 either way around the adjusted light
#define HYST_BAND   0.08f   // log10 units: about 20 %
#define BRIGHTEN_MS 2000u
#define DARKEN_MS   10000u
#define OFF_SCALE   1000.0f

// Light level on the curve's axis; the bins sit at x = 0, 1, 2, 3, 4 (0, 9, 99, 999, 9999 lx).
static float lx(float lux)
{
    return log10f((lux > 0 ? lux : 0) + 1.0f);
}

// Perceptual scale: square root of the brightness fraction.
static float q_of(float pct)
{
    return sqrtf((pct < 0 ? 0 : pct) / 100.0f);
}

static float pct_of(float q)
{
    if (q < 0) {
        q = 0;
    }
    if (q > 1) {
        q = 1;
    }
    return 100.0f * q * q;
}

static float bin_lux(int i)
{
    return powf(10.0f, (float)i) - 1.0f;
}

/** Bin below x and the weight of the bin above (0..1). */
static int bin_pos(float x, float *t)
{
    if (x <= 0) {
        *t = 0;
        return 0;
    }
    if (x >= ADAPT_BINS - 1) {
        *t = 1;
        return ADAPT_BINS - 2;
    }
    const int i = (int)x;
    *t = x - (float)i;
    return i;
}

static float learned_q(const adapt_curve_t *c, float x)
{
    float t;
    const int i = bin_pos(x, &t);
    return ((1 - t) * c->off[i] + t * c->off[i + 1]) / OFF_SCALE;
}

static float curve_q(const adapt_curve_t *c, float lux)
{
    return q_of(ambient_curve_pct(lux)) + learned_q(c, lx(lux));
}

int adapt_curve_pct(const adapt_curve_t *c, float lux)
{
    return (int)lroundf(pct_of(curve_q(c, lux)));
}

void adapt_init(adapt_t *a, const adapt_curve_t *curve)
{
    memset(a, 0, sizeof(*a));
    if (curve) {
        a->curve = *curve;
    }
}

bool adapt_curve_learned(const adapt_curve_t *c)
{
    for (int i = 0; i < ADAPT_BINS; i++) {
        if (c->off[i] != 0) {
            return true;
        }
    }
    return false;
}

void adapt_reset(adapt_t *a)
{
    memset(&a->curve, 0, sizeof(a->curve));
    a->hold = false;
    a->have_target = false;  // next update: target from the built-in curve
    a->out_ms = 0;
}

void adapt_user_set(adapt_t *a, float lux, int pct)
{
    if (pct < 0) {
        pct = 0;
    }
    if (pct > 100) {
        pct = 100;
    }
    if (lux >= 0) {
        // Smallest change of the two bins around lux that makes the curve pass through pct:
        // each moves in proportion to its interpolation weight.
        const float x = lx(lux);
        float t;
        const int i = bin_pos(x, &t);
        const float err = q_of((float)pct) - curve_q(&a->curve, lux);
        const float norm = (1 - t) * (1 - t) + t * t;
        float v[ADAPT_BINS];  // curve value at each bin
        for (int k = 0; k < ADAPT_BINS; k++) {
            v[k] = q_of(ambient_curve_pct(bin_lux(k))) + a->curve.off[k] / OFF_SCALE;
        }
        v[i] += err * (1 - t) / norm;
        v[i + 1] += err * t / norm;
        // Keep it monotonic: bins above never darker, bins below never brighter.
        for (int k = i + 2; k < ADAPT_BINS; k++) {
            if (v[k] < v[k - 1]) {
                v[k] = v[k - 1];
            }
        }
        for (int k = i - 1; k >= 0; k--) {
            if (v[k] > v[k + 1]) {
                v[k] = v[k + 1];
            }
        }
        for (int k = 0; k < ADAPT_BINS; k++) {
            float off = (v[k] - q_of(ambient_curve_pct(bin_lux(k)))) * OFF_SCALE;
            off = off > OFF_SCALE ? OFF_SCALE : (off < -OFF_SCALE ? -OFF_SCALE : off);
            a->curve.off[k] = (int16_t)lroundf(off);
        }
        a->ref_lux = lux;
        a->hold = true;
    } else {
        a->hold = false;  // no reading: nothing to learn from, just take the value
    }
    a->target = pct;
    a->have_target = lux >= 0;
    a->out_ms = 0;
}

int adapt_update(adapt_t *a, float lux, uint32_t dt_ms)
{
    if (lux < 0) {
        return a->have_target ? a->target : -1;
    }
    if (!a->have_target) {
        a->have_target = true;
        a->hold = false;
        a->ref_lux = lux;
        a->target = adapt_curve_pct(&a->curve, lux);
        a->out_ms = 0;
        return a->target;
    }
    const float d = lx(lux) - lx(a->ref_lux);
    const float band = a->hold ? HOLD_BAND : HYST_BAND;
    if (fabsf(d) <= band) {
        a->out_ms = 0;
        return a->target;
    }
    const int dir = d > 0 ? 1 : -1;
    if (dir != a->out_dir) {
        a->out_dir = dir;
        a->out_ms = 0;
    }
    a->out_ms += dt_ms;
    if (a->out_ms < (dir > 0 ? BRIGHTEN_MS : DARKEN_MS)) {
        return a->target;
    }
    a->hold = false;
    a->ref_lux = lux;
    a->target = adapt_curve_pct(&a->curve, lux);
    a->out_ms = 0;
    return a->target;
}
