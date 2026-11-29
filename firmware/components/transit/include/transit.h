#pragma once
// Background fetching of Wiener Linien + ÖBB departures for the configured board.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "board.h"

typedef struct {
    int64_t wl_updated;     // UTC seconds of the last successful WL update, 0 = never
    int64_t oebb_updated;   // same for ÖBB
    bool    wl_error;       // last WL attempt failed
    bool    oebb_error;     // last ÖBB attempt failed
} transit_status_t;

/** Start the fetch task (waits for Wi-Fi + time sync on its own). */
esp_err_t transit_start(void);

/**
 * Copy the current board data (g_board_row_count rows, at most max_rows) and
 * status. Safe to call from the LVGL task.
 */
void transit_snapshot(board_row_data_t *rows, size_t max_rows, transit_status_t *status);
