#pragma once
// Departure board model: which lines/directions are shown and the departures
// collected for them. Pure C, host-testable.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BOARD_DIRS       2   // [0] = default direction, [1] = opposite (shown after a tap)
#define BOARD_MAX_DEPS   12  // departures kept per direction
#define BOARD_SHOW_DEPS  3   // departures shown per row

typedef enum {
    TRANSIT_SRC_WL,     // Wiener Linien OGD monitor
    TRANSIT_SRC_OEBB,   // ÖBB HAFAS stboard.exe
} transit_src_t;

typedef struct {
    const char *label;      // direction text in the UI, e.g. "Karlsplatz"
    int         wl_rbl;     // WL: stop ID (RBL) serving this direction
    const char *oebb_via;   // ÖBB: dirInput station ID that defines this direction
} board_dir_cfg_t;

typedef struct {
    const char     *badge;       // "U2", "O", "S"
    uint32_t        badge_bg;    // 0xRRGGBB
    uint32_t        badge_fg;
    transit_src_t   src;
    const char     *line_match;  // WL: exact line name; ÖBB: product prefix (e.g. "S ")
    board_dir_cfg_t dir[BOARD_DIRS];
} board_row_cfg_t;

typedef struct {
    int64_t when;       // departure, UTC seconds (real-time if available, else planned)
    bool    realtime;
} board_dep_t;

typedef struct {
    board_dep_t deps[BOARD_MAX_DEPS];
    int         count;
} board_dir_data_t;

typedef struct {
    board_dir_data_t dir[BOARD_DIRS];
} board_row_data_t;

// Station configuration (board_config.c).
extern const board_row_cfg_t g_board_rows[];
extern const size_t          g_board_row_count;
extern const char *const     g_board_oebb_station;   // ÖBB evaId of the stop
extern const int             g_board_min_minutes;    // hide departures sooner than this

void board_dir_clear(board_dir_data_t *d);

/** Insert a departure keeping the list sorted; drops the latest when full. */
void board_dir_add(board_dir_data_t *d, int64_t when, bool realtime);

/**
 * Next departures that are at least min_minutes away from now.
 * Fills up to max_out minute values (rounded down) and real-time flags.
 * Returns the number written.
 */
int board_next(const board_dir_data_t *d, int64_t now, int min_minutes,
               int out_minutes[], bool out_realtime[], int max_out);
