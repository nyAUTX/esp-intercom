#pragma once
// Automatic brightness that learns from manual adjustments (the approach of Android's
// adaptive brightness, simplified). Pure C, host-testable.
//
// - Curve: the built-in lux -> brightness curve plus a learned correction. The correction is
//   stored for 5 lux ranges (bins at about 0, 10, 100, 1000 and 10000 lx) in a perceptual
//   scale (square root of the brightness) and interpolated over log10(lux + 1).
// - Adjusting by hand at some light level corrects the two bins around it so the curve passes
//   through the chosen value there; other light levels keep their setting. The curve stays
//   monotonic (more light never means a darker screen).
// - Short-term hold: right after an adjustment the chosen value is kept exactly, as long as
//   the light stays within a factor of about 1.6 of the light at that moment.
// - Hysteresis: a new target only after the light has changed by more than about 20 % for a
//   while: 2 s when it gets brighter, 10 s when it gets darker (no flicker from shadows).

#include <stdbool.h>
#include <stdint.h>

#define ADAPT_BINS 5

/** Learned correction per bin, in 1/1000 of the perceptual scale (saved in NVS). */
typedef struct {
    int16_t off[ADAPT_BINS];
} adapt_curve_t;

typedef struct {
    adapt_curve_t curve;
    bool     have_target;
    bool     hold;        // a manual value is being held
    float    ref_lux;     // light level the current target belongs to
    int      target;      // brightness in percent
    uint32_t out_ms;      // how long the light has been outside the band around ref_lux
    int      out_dir;     // +1 brighter, -1 darker
} adapt_t;

/** Start with a learned curve (NULL = none). */
void adapt_init(adapt_t *a, const adapt_curve_t *curve);

/** Brightness (0..100 %) of a learned curve at a light level. */
int adapt_curve_pct(const adapt_curve_t *c, float lux);

/** The user chose pct at this light level: learn it and hold it while the light stays. */
void adapt_user_set(adapt_t *a, float lux, int pct);

/**
 * Call regularly (e.g. every second) with the current light (negative = no reading) and the
 * time since the last call. Returns the target brightness in percent, or -1 if there is none
 * yet (no reading so far).
 */
int adapt_update(adapt_t *a, float lux, uint32_t dt_ms);

/** True if a curve has a learned correction. */
bool adapt_curve_learned(const adapt_curve_t *c);

/** Forget everything learned (back to the built-in curve, no hold). */
void adapt_reset(adapt_t *a);
