#pragma once
// Parsers for the Wiener Linien and ÖBB responses. Pure C + cJSON, host-testable.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * Called once per departure found in a Wiener Linien monitor response.
 * barrier_free: 1 low-floor vehicle, 0 not, -1 not reported.
 */
typedef void (*wl_dep_cb_t)(void *ctx, int rbl, const char *line, const char *towards,
                            int64_t when, bool realtime, int barrier_free);

/**
 * Called once per affected line of a disruption ("Störung") in a Wiener Linien monitor
 * response (requested with activateTrafficInfo=stoerungkurz/stoerunglang).
 * title: e.g. "U1: Schadhaftes Fahrzeug"; text: the German description.
 */
typedef void (*wl_info_cb_t)(void *ctx, const char *line, const char *title, const char *text);

/**
 * Parse a Wiener Linien /ogd_realtime/monitor response.
 * Uses timeReal when present (realtime = true), else timePlanned.
 * info_cb (may be NULL) gets the active disruptions, once per related line; elevator
 * notices are skipped.
 * Returns the number of departures reported, or -1 on a malformed response.
 */
int wl_parse_monitor(const char *json, size_t len, wl_dep_cb_t cb, wl_info_cb_t info_cb, void *ctx);

/**
 * Called once per departure in a Wiener Linien timetable (EFA departure monitor) response.
 * dir: 'H' or 'R' - the line's two directions in the timetable (outbound / return), the same
 * for every destination of that direction (also short-turns). dest without the "Wien " prefix.
 */
typedef void (*wl_efa_dep_cb_t)(void *ctx, const char *line, char dir, const char *dest, int64_t when,
                                bool realtime);

/**
 * Parse a Wiener Linien EFA XML_DM_REQUEST response (outputFormat=JSON, ogd_routing).
 * Times are Vienna local (dateTime, or realDateTime when present = live) converted to UTC.
 * Returns the number of departures reported, or -1 on a malformed response.
 */
int wl_parse_efa_dm(const char *json, size_t len, wl_efa_dep_cb_t cb, void *ctx);

/** Train type, derived from the remarks of an ÖBB journey (mgate only). */
typedef enum {
    OEBB_VEHICLE_UNKNOWN = 0,         // not reported (stboard.exe)
    OEBB_VEHICLE_CITYJET_DESIRO,      // no quiet zone: Cityjet Desiro ML
    OEBB_VEHICLE_CITYJET_DOPPELSTOCK, // quiet zone ("Ruhezone"): double-deck Cityjet
} oebb_vehicle_t;

/**
 * Called once per ÖBB departure. when = real-time departure if known, delay_min = real-time
 * minus planned in whole minutes (0 = on time or no real-time data, negative = early).
 * cancelled: the train doesn't run (when = planned time, no real-time). vehicle: oebb_vehicle_t.
 */
typedef void (*oebb_dep_cb_t)(void *ctx, const char *product, const char *destination,
                              int64_t when, bool realtime, int delay_min, bool cancelled, int vehicle);

/**
 * Parse an ÖBB stboard.exe "tickerDataOnly" response ("journeysObj = {...}",
 * ISO-8859-1 encoded). Times are converted from Vienna local time to UTC.
 * Returns the number of departures reported, or -1 on a malformed response.
 */
int oebb_parse_stboard(const char *body, size_t len, oebb_dep_cb_t cb, void *ctx);

/**
 * Parse an ÖBB HAFAS "mgate" StationBoard response (JSON, UTF-8).
 * Live data: a departure with a real-time time (stbStop.dTimeR) is reported with
 * realtime = true and that time; without dTimeR it is timetable-only (dTimeS).
 * Cancelled departures (dCncl) are skipped. product = prodL[].nameS, e.g. "S 1", "REX 2".
 * vehicle from the journey's remarks (common.remL codes): "HD" (Ruhezone) = double-deck
 * Cityjet, otherwise Cityjet Desiro ML.
 * Returns the number of departures reported, or -1 on an error response (err != "OK").
 */
int oebb_parse_mgate(const char *json, size_t len, oebb_dep_cb_t cb, void *ctx);

/**
 * Clean an ÖBB text field that has already been converted to UTF-8: decode
 * HTML entities (&#252; &amp; ...) and strip tags (<b>...</b>).
 * Always NUL-terminates; truncates to out_size (may cut a multi-byte char only
 * at the very end, which LVGL tolerates).
 */
void oebb_clean_text(const char *in, size_t in_len, char *out, size_t out_size);
