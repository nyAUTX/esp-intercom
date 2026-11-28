#pragma once
// Pure time helpers (no libc timezone support needed, host-testable).

#include <stdbool.h>
#include <stdint.h>

/** Seconds since 1970-01-01T00:00:00Z for a UTC civil date/time. */
int64_t vt_utc_from_civil(int year, int month, int day, int hour, int min, int sec);

/** True if the UTC instant falls in EU summer time (CEST). */
bool vt_is_eu_summer_time(int64_t utc);

/** Convert Vienna local wall-clock time (CET/CEST) to UTC seconds. */
int64_t vt_vienna_to_utc(int year, int month, int day, int hour, int min);

/**
 * Parse an ISO-8601 timestamp with numeric offset, as used by Wiener Linien:
 * "2026-11-28T15:50:25.000+0100" (fraction and offset colon optional).
 */
bool vt_parse_iso8601(const char *s, int64_t *out_utc);
