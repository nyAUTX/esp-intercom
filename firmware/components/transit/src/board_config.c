#include "board.h"

// Praterstern. IDs verified 2026-11-28:
//   WL RBLs from wienerlinien-ogd-haltepunkte.csv + live monitor responses.
//   ÖBB: 8100349 = "Wien Praterstern Bahnhof" (railway side), direction filter
//   via dirInput: 8101433 = Wien Rennweg Bahnhst, 1292101 = Wien Floridsdorf.
//
//   WL timetable (EFA, ogd_routing): stop 60201040 = "Wien, Praterstern". Directions there:
//   H/R per line (U1 H = Leopoldau, U2 H = Karlsplatz, O H = Bruno-Marek-Allee).
//
// Note: the S-Bahn Stammstrecke Praterstern - Hauptbahnhof is closed from
// 2026-09-07 until end of October 2027, so the "Rennweg" S-Bahn direction
// has no departures until then.

const char *const g_board_oebb_station = "8100349";
const char *const g_board_wl_stop = "60201040";
const int g_board_min_minutes = 5;  // closer departures are not reachable on foot

const board_row_cfg_t g_board_rows[] = {
    {
        .badge = "U2", .badge_bg = 0xA762A3, .badge_fg = 0xFFFFFF,
        .src = TRANSIT_SRC_WL, .line_match = "U2",
        .dir = {
            { .label = "Karlsplatz",  .wl_rbl = 4260, .dest_label_lines = "*", .wl_tt_dir = 'H' },
            { .label = "Seestadt",    .wl_rbl = 4263, .dest_label_lines = "*", .wl_tt_dir = 'R' },
        },
    },
    {
        .badge = "U1", .badge_bg = 0xE20210, .badge_fg = 0xFFFFFF,
        .src = TRANSIT_SRC_WL, .line_match = "U1",
        .dir = {
            { .label = "Oberlaa",     .wl_rbl = 4112, .dest_label_lines = "*", .wl_tt_dir = 'R' },
            { .label = "Leopoldau",   .wl_rbl = 4117, .dest_label_lines = "*", .wl_tt_dir = 'H' },
        },
    },
    {
        .badge = "O", .badge_bg = 0xC4161C, .badge_fg = 0xFFFFFF,
        .src = TRANSIT_SRC_WL, .line_match = "O",
        .hide_access = true,
        .dir = {
            { .label = "Raxstraße",         .wl_rbl = 3450, .dest_label_lines = "*", .wl_tt_dir = 'R' },
            { .label = "Bruno-Marek-Allee", .wl_rbl = 311, .dest_label_lines = "*", .wl_tt_dir = 'H' },
        },
    },
    {
        .badge = "S", .badge_icon = "sbahn", .badge_bg = 0x0097D9, .badge_fg = 0xFFFFFF,
        .src = TRANSIT_SRC_OEBB, .line_match = "S |REX ",  // S-Bahn + REX, row and overview
        // S7 and REX 7 leave the Stammstrecke towards Kaiserebersdorf / Flughafen Wien
        // (not via Meidling): their times get an aeroplane icon.
        .airport_lines = "S7|REX7",
        .dir = {
            // Southbound, filtered via Rennweg. Always labelled "Meidling"; airport trains
            // are marked with an aeroplane icon next to their time instead.
            // Stammstrecke closed southbound until October 2027 (for now: fixed text).
            { .label = "Meidling",    .oebb_via = "8101433", .next_service = "Oktober 2027" },
            { .label = "Floridsdorf", .oebb_via = "1292101" },
        },
    },
};

const size_t g_board_row_count = sizeof(g_board_rows) / sizeof(g_board_rows[0]);
