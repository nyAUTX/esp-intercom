#pragma once
// Departure board model: which lines/directions are shown and the departures
// collected for them. Pure C, host-testable.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BOARD_DIRS       2   // [0] = default direction, [1] = opposite (shown after a tap)
#define BOARD_MAX_DEPS   20  // departures kept per direction (room for the 16 in the detail view)
#define BOARD_SHOW_DEPS  3   // departures shown per row
#define BOARD_DETAIL_DEPS 15 // departures shown in the long-press overview (below the clock)
#define BOARD_LINE_LEN   8
#define BOARD_DEST_LEN   40

typedef enum {
    TRANSIT_SRC_WL,     // Wiener Linien OGD monitor
    TRANSIT_SRC_OEBB,   // ÖBB HAFAS stboard.exe
} transit_src_t;

typedef struct {
    const char *label;      // direction text in the UI, e.g. "Karlsplatz" (also the fallback)
    const char *dest_label_lines;  // row text = destination of the next departure:
                                   //   NULL = never (fixed label), "*" = always,
                                   //   else only for these line prefixes ("S7|REX7")
    int         wl_rbl;     // WL: stop ID (RBL) serving this direction
    const char *oebb_via;   // ÖBB: dirInput station ID that defines this direction
    char        wl_tt_dir;  // WL: this direction in the WL timetable, 'H' or 'R' (0 = none):
                            // scheduled departures fill the long-press overview after the live ones
    const char *next_service;  // shown as "Nächste Abfahrt" when this direction has no departures
                               // at all (e.g. "Oktober 2027" during a line closure), NULL = none
} board_dir_cfg_t;

typedef struct {
    const char     *badge;       // "U2", "O", "S"
    const char     *badge_icon;  // optional image instead of the text badge ("sbahn"), NULL = text
    uint32_t        badge_bg;    // 0xRRGGBB
    uint32_t        badge_fg;
    transit_src_t   src;
    const char     *line_match;  // WL: exact line name; ÖBB: product prefixes, '|'-separated ("S |REX ")
    const char     *airport_lines;  // lines that go to the airport ("S7|REX7"): aeroplane icon
    bool            hide_access;    // don't show the accessibility line/dot under the times
    const char     *row_prefix;  // only lines starting with this in the row's 3 times (NULL = all);
                                 // the long-press overview always shows everything
    board_dir_cfg_t dir[BOARD_DIRS];
} board_row_cfg_t;

typedef struct {
    int64_t when;                   // departure, UTC seconds (real-time if available, else planned)
    bool    realtime;
    char    line[BOARD_LINE_LEN];   // e.g. "S3", "U1"
    char    dest[BOARD_DEST_LEN];   // destination, UTF-8
    int8_t  barrier_free;           // 1 = low-floor / barrier-free, 0 = not, -1 = unknown (ÖBB)
    uint8_t vehicle;                // ÖBB train type (oebb_vehicle_t), 0 = unknown
    int16_t delay;                  // ÖBB: minutes late (real-time minus planned), 0 = on time
    bool    cancelled;              // ÖBB: doesn't run (when = planned); only in the detail view
} board_dep_t;

typedef struct {
    board_dep_t deps[BOARD_MAX_DEPS];
    int         count;
} board_dir_data_t;

#define BOARD_ALERT_LEN 512  // disruption text(s) of a row, UTF-8

typedef struct {
    board_dir_data_t dir[BOARD_DIRS];
    char             alert[BOARD_ALERT_LEN];  // WL: current disruption(s) of the line, "" = none
} board_row_data_t;

// Station configuration (board_config.c).
extern const board_row_cfg_t g_board_rows[];
extern const size_t          g_board_row_count;
extern const char *const     g_board_oebb_station;   // ÖBB evaId of the stop
extern const char *const     g_board_wl_stop;        // WL timetable (EFA) stop ID of the station
extern const int             g_board_min_minutes;    // hide departures sooner than this

void board_dir_clear(board_dir_data_t *d);

/**
 * Add a disruption text to a row's alert line: joined with "  +++  ", the same text only
 * once; whatever doesn't fit is cut at a character boundary.
 */
void board_alert_append(char *alert, size_t cap, const char *text);

/**
 * The disruption text without a leading "Linie U1: " (the badge already shows the line).
 * Returns a pointer into text, or text itself when there is no such prefix.
 */
const char *board_alert_strip_line(const char *text);

/**
 * Insert a departure keeping the list sorted; drops the latest when full.
 * line/dest may be NULL; barrier_free: 1 yes, 0 no, -1 unknown.
 */
board_dep_t *board_dir_add(board_dir_data_t *d, int64_t when, bool realtime, const char *line, const char *dest,
                           int barrier_free);  // returns the inserted entry (NULL if dropped)

/**
 * Append the departures of extra that come after everything in d (more than 60 s after its
 * last departure, or after now if d is empty). Used to add timetable departures behind the
 * live ones without duplicates. Returns the number added.
 */
int board_dir_append_later(board_dir_data_t *d, const board_dir_data_t *extra, int64_t now);

/**
 * Give departures without a train type (vehicle 0) the type of the same train in old: same
 * line, planned departure (when minus delay) within 60 s. Keeps the ÖBB train icons while
 * the fallback source, which has no train types, is in use. Returns the number filled in.
 */
int board_dir_keep_vehicles(board_dir_data_t *d, const board_dir_data_t *old);

/**
 * Next departures that are at least min_minutes away from now.
 * Fills up to max_out minute values (rounded down) and real-time flags.
 * Returns the number written.
 */
int board_next(const board_dir_data_t *d, int64_t now, int min_minutes,
               int out_minutes[], bool out_realtime[], int max_out);

/**
 * Same filter as board_next, but returns pointers to the departures themselves
 * (for the detail overview). Returns the number written.
 */
int board_next_deps(const board_dir_data_t *d, int64_t now, int min_minutes,
                    const board_dep_t *out[], int max_out);

/** Long-press detail view: everything still to come, including cancelled trains. */
int board_detail_deps(const board_dir_data_t *d, int64_t now, const board_dep_t *out[], int max_out);

/** Like board_next_deps, but only departures whose line starts with prefix (NULL/"" = all). */
int board_next_deps_prefix(const board_dir_data_t *d, int64_t now, int min_minutes, const char *prefix,
                           const board_dep_t *out[], int max_out);

/** True if the departure goes to the airport: line in airport_lines or destination "Flughafen". */
bool board_dep_to_airport(const board_dep_t *d, const char *airport_lines);

/** True if product starts with one of the '|'-separated prefixes in list (e.g. "S |REX "). */
bool board_product_matches(const char *product, const char *list);

/** Normalise an ÖBB product name for display: "S 3" -> "S3", "REX 2" -> "REX2". */
void board_short_line(const char *product, char *out, size_t out_size);
