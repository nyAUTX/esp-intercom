#include "board.h"

// Praterstern. IDs verified 2026-11-28:
//   WL RBLs from wienerlinien-ogd-haltepunkte.csv + live monitor responses.
//   ÖBB: 8100349 = "Wien Praterstern Bahnhof" (railway side), direction filter
//   via dirInput: 8101433 = Wien Rennweg Bahnhst, 1292101 = Wien Floridsdorf.
//
// Note: the S-Bahn Stammstrecke Praterstern - Hauptbahnhof is closed from
// 2026-09-07 until end of October 2027, so the "Rennweg" S-Bahn direction
// has no departures until then.

const char *const g_board_oebb_station = "8100349";
const int g_board_min_minutes = 5;  // closer departures are not reachable on foot

const board_row_cfg_t g_board_rows[] = {
    {
        .badge = "U2", .badge_bg = 0xA762A3, .badge_fg = 0xFFFFFF,
        .src = TRANSIT_SRC_WL, .line_match = "U2",
        .dir = {
            { .label = "Karlsplatz",  .wl_rbl = 4260 },
            { .label = "Seestadt",    .wl_rbl = 4263 },
        },
    },
    {
        .badge = "U1", .badge_bg = 0xE20210, .badge_fg = 0xFFFFFF,
        .src = TRANSIT_SRC_WL, .line_match = "U1",
        .dir = {
            { .label = "Oberlaa",     .wl_rbl = 4112 },
            { .label = "Leopoldau",   .wl_rbl = 4117 },
        },
    },
    {
        .badge = "O", .badge_bg = 0xC4161C, .badge_fg = 0xFFFFFF,
        .src = TRANSIT_SRC_WL, .line_match = "O",
        .dir = {
            { .label = "Raxstraße",         .wl_rbl = 3450 },
            { .label = "Bruno-Marek-Allee", .wl_rbl = 311 },
        },
    },
    {
        .badge = "S", .badge_icon = "sbahn", .badge_bg = 0x0097D9, .badge_fg = 0xFFFFFF,
        .src = TRANSIT_SRC_OEBB, .line_match = "S ",
        .dir = {
            { .label = "Rennweg",     .oebb_via = "8101433" },
            { .label = "Floridsdorf", .oebb_via = "1292101" },
        },
    },
};

const size_t g_board_row_count = sizeof(g_board_rows) / sizeof(g_board_rows[0]);
