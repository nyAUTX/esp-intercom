// Transit glue for the simulator:
//  - transit_start / transit_snapshot pick the normal or the mock build of transit_fetch.c
//    (compiled twice, see CMakeLists.txt) according to --mock.
//  - transit_fetch.c calls the parsers through the sim_* wrappers below. With live data they
//    pass straight through. With --fixtures they shift every departure by the same amount so
//    the recorded responses (captured on different days) start "now": the first departure of
//    a response 1 minute from now (timetable: 50 minutes, as requested). The offset is kept,
//    so the times count down, and moved forward again every 30 minutes.
#include <stdlib.h>
#include <time.h>
#include "esp_log.h"
#include "sim.h"
#include "transit.h"
#include "transit_parse.h"

esp_err_t transit_start_real(void);
esp_err_t transit_start_mock(void);
void transit_snapshot_real(board_row_data_t *rows, size_t max_rows, transit_status_t *status);
void transit_snapshot_mock(board_row_data_t *rows, size_t max_rows, transit_status_t *status);

esp_err_t transit_start(void)
{
    if (g_sim.mock) {
        ESP_LOGW("transit", "MOCK disruptions on (CONFIG_TRANSIT_MOCK_DISRUPTIONS)");
    }
    return g_sim.mock ? transit_start_mock() : transit_start_real();
}

void transit_snapshot(board_row_data_t *rows, size_t max_rows, transit_status_t *status)
{
    (g_sim.mock ? transit_snapshot_mock : transit_snapshot_real)(rows, max_rows, status);
}

// ---------------------------------------------------------------------------
// Time shift for fixtures
// ---------------------------------------------------------------------------

#define REANCHOR_S   (30 * 60)
#define EFA_AHEAD_S  (50 * 60)  // transit_fetch.c asks the timetable for departures from now + 50 min
#define MAX_ANCHORS  8

typedef struct {
    int64_t first;        // first departure in the recorded response (identifies it)
    int64_t shift;        // seconds added to every departure
    int64_t anchored_at;  // when the shift was chosen
} anchor_t;

static anchor_t s_anchor[MAX_ANCHORS];

static void min_update(int64_t *first, int64_t when)
{
    if (*first == 0 || when < *first) {
        *first = when;
    }
}

static int64_t shift_for(int64_t first, int64_t ahead)
{
    if (first == 0) {
        return 0;
    }
    const int64_t now = (int64_t)time(NULL);
    anchor_t *a = NULL;
    for (int i = 0; i < MAX_ANCHORS && a == NULL; i++) {
        if (s_anchor[i].first == first) {
            a = &s_anchor[i];
        }
    }
    if (a == NULL) {  // new response: take a free (or the oldest) slot
        a = &s_anchor[0];
        for (int i = 1; i < MAX_ANCHORS; i++) {
            if (s_anchor[i].anchored_at < a->anchored_at) {
                a = &s_anchor[i];
            }
        }
        a->first = first;
        a->anchored_at = 0;
    }
    if (a->anchored_at == 0 || now - a->anchored_at > REANCHOR_S) {
        a->shift = (now + ahead - first) / 60 * 60;  // whole minutes: keeps the seconds of each time
        a->anchored_at = now;
        ESP_LOGI("fixtures", "recorded departures shifted by %+lld min", (long long)(a->shift / 60));
    }
    return a->shift;
}

// --- WL monitor ---

typedef struct {
    wl_dep_cb_t  cb;
    wl_info_cb_t info_cb;
    void        *ctx;
    int64_t      shift, first;
} wl_wrap_t;

static void wl_first(void *ctx, int rbl, const char *line, const char *towards, int64_t when, bool realtime, int bf)
{
    min_update(&((wl_wrap_t *)ctx)->first, when);
}

static void wl_fwd(void *ctx, int rbl, const char *line, const char *towards, int64_t when, bool realtime, int bf)
{
    const wl_wrap_t *w = ctx;
    w->cb(w->ctx, rbl, line, towards, when + w->shift, realtime, bf);
}

static void wl_info_fwd(void *ctx, const char *line, const char *title, const char *text)
{
    const wl_wrap_t *w = ctx;
    if (w->info_cb) {
        w->info_cb(w->ctx, line, title, text);
    }
}

int sim_wl_parse_monitor(const char *json, size_t len, wl_dep_cb_t cb, wl_info_cb_t info_cb, void *ctx)
{
    if (!g_sim.fixtures) {
        return wl_parse_monitor(json, len, cb, info_cb, ctx);
    }
    wl_wrap_t w = { .cb = cb, .info_cb = info_cb, .ctx = ctx };
    wl_parse_monitor(json, len, wl_first, NULL, &w);
    w.shift = shift_for(w.first, 60);
    return wl_parse_monitor(json, len, wl_fwd, wl_info_fwd, &w);
}

// --- WL timetable (EFA) ---

typedef struct {
    wl_efa_dep_cb_t cb;
    void           *ctx;
    int64_t         shift, first;
} efa_wrap_t;

static void efa_first(void *ctx, const char *line, char dir, const char *dest, int64_t when, bool realtime)
{
    min_update(&((efa_wrap_t *)ctx)->first, when);
}

static void efa_fwd(void *ctx, const char *line, char dir, const char *dest, int64_t when, bool realtime)
{
    const efa_wrap_t *w = ctx;
    w->cb(w->ctx, line, dir, dest, when + w->shift, realtime);
}

int sim_wl_parse_efa_dm(const char *json, size_t len, wl_efa_dep_cb_t cb, void *ctx)
{
    if (!g_sim.fixtures) {
        return wl_parse_efa_dm(json, len, cb, ctx);
    }
    efa_wrap_t w = { .cb = cb, .ctx = ctx };
    wl_parse_efa_dm(json, len, efa_first, &w);
    w.shift = shift_for(w.first, EFA_AHEAD_S);
    return wl_parse_efa_dm(json, len, efa_fwd, &w);
}

// --- ÖBB (mgate and stboard.exe) ---

typedef struct {
    oebb_dep_cb_t cb;
    void         *ctx;
    int64_t       shift, first;
} oebb_wrap_t;

static void oebb_first(void *ctx, const char *product, const char *dest, int64_t when, bool realtime, int delay,
                       bool cancelled, int vehicle)
{
    min_update(&((oebb_wrap_t *)ctx)->first, when);
}

static void oebb_fwd(void *ctx, const char *product, const char *dest, int64_t when, bool realtime, int delay,
                     bool cancelled, int vehicle)
{
    const oebb_wrap_t *w = ctx;
    w->cb(w->ctx, product, dest, when + w->shift, realtime, delay, cancelled, vehicle);
}

typedef int (*oebb_parser_t)(const char *, size_t, oebb_dep_cb_t, void *);

static int oebb_shifted(oebb_parser_t parse, const char *body, size_t len, oebb_dep_cb_t cb, void *ctx)
{
    if (!g_sim.fixtures) {
        return parse(body, len, cb, ctx);
    }
    oebb_wrap_t w = { .cb = cb, .ctx = ctx };
    parse(body, len, oebb_first, &w);
    w.shift = shift_for(w.first, 60);
    return parse(body, len, oebb_fwd, &w);
}

int sim_oebb_parse_stboard(const char *body, size_t len, oebb_dep_cb_t cb, void *ctx)
{
    return oebb_shifted(oebb_parse_stboard, body, len, cb, ctx);
}

int sim_oebb_parse_mgate(const char *json, size_t len, oebb_dep_cb_t cb, void *ctx)
{
    return oebb_shifted(oebb_parse_mgate, json, len, cb, ctx);
}
