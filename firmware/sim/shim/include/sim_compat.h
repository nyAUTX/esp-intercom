#pragma once
// Force-included into every firmware and shim source of the simulator (not into LVGL):
// the few POSIX/newlib functions the firmware uses that MinGW lacks.

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

size_t strlcpy(char *dst, const char *src, size_t size);

// The board sets TZ to Vienna (CET-1CEST,M3.5.0,M10.5.0/3); the Windows C runtime can't do the
// EU rules, so local time is computed with the firmware's own vienna_time helpers instead.
struct tm *sim_localtime_r(const time_t *t, struct tm *out);
#undef localtime_r
#define localtime_r sim_localtime_r
