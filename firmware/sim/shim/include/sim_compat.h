#pragma once
// Force-included into every firmware and shim source of the simulator (not into LVGL):
// the few POSIX/newlib functions the firmware uses that MinGW lacks, and the run-time
// switches for the firmware's mock data.

#include <stdbool.h>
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

// transit_fetch.c is built with CONFIG_TRANSIT_MOCK_DISRUPTIONS; each of its mocks asks
// TRANSIT_MOCK_ENABLED(...) and the control window switches them (sim_controls.c).
typedef enum {
    SIM_MOCK_WL_ALERT,    // U2 disruption
    SIM_MOCK_SINGLE_DEP,  // O towards Bruno-Marek-Allee: one departure, 60 min ahead
    SIM_MOCK_CANCEL,      // ÖBB: 2nd departure of each direction cancelled
    SIM_MOCK_DELAY,       // ÖBB: 3rd departure 4 minutes late
    SIM_MOCK_COUNT
} sim_mock_t;

bool sim_mock_enabled(sim_mock_t mock);
#define TRANSIT_MOCK_ENABLED(what) sim_mock_enabled(SIM_MOCK_##what)
