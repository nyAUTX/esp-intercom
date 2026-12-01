#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "net.h"
#include "transit.h"
#include "transit_parse.h"
#include "cJSON.h"

static const char *TAG = "transit";

// cJSON creates thousands of ~64-byte nodes per response. Small allocations normally go to
// internal RAM, so every parse briefly used ~100 KB of it and fragmented it (TLS and the
// Wi-Fi link need that RAM). Put all cJSON allocations into PSRAM instead.
static void *cjson_psram_malloc(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(size);
}

#define MAX_ROWS            8
// Wiener Linien: ONE request for all rows and both directions (6 stopIds), every 15 s
// (their fair-use minimum). ÖBB: one request per direction filter (2), every 40 s - the
// stboard endpoint can only filter one direction per call and is unofficial.
// Mock data (CONFIG_TRANSIT_MOCK_DISRUPTIONS): on the board every mock is on. The PC simulator
// defines this to switch each one at run time (firmware/sim, control window).
#ifndef TRANSIT_MOCK_ENABLED
#define TRANSIT_MOCK_ENABLED(what) 1
#endif

#define WL_PERIOD_S         15
#define OEBB_PERIOD_S       40
#define RETRY_PERIOD_S      15
// WL timetable (EFA) to fill the long-press overview beyond the ~70 minutes the realtime
// monitor covers: one request (U-Bahn + tram, 100 departures = ~90 minutes) every 10 minutes,
// starting 50 minutes ahead.
#define SCHED_PERIOD_S      600
#define SCHED_RETRY_S       120
#define SCHED_AHEAD_S       (50 * 60)
#define HTTP_MAX_BODY       (256 * 1024)
#define URL_MAX             512

#define WL_URL_BASE   "https://www.wienerlinien.at/ogd_realtime/monitor?"
// Disruptions ("Störungen") of the requested lines come with the same response.
#define WL_URL_INFO   "&activateTrafficInfo=stoerungkurz&activateTrafficInfo=stoerunglang"
// ÖBB primary: HAFAS mgate (JSON). Has live data for every train that reports it (dTimeR),
// also when on time. Needs the client ID of ÖBB's own web timetable (menuconfig).
#define OEBB_MGATE_URL "https://fahrplan.oebb.at/bin/mgate.exe"
#define OEBB_MGATE_FMT "{\"id\":\"1\",\"ver\":\"1.67\",\"lang\":\"deu\","                                   \
                       "\"auth\":{\"type\":\"AID\",\"aid\":\"%s\"},"                                       \
                       "\"client\":{\"id\":\"OEBB\",\"type\":\"WEB\",\"name\":\"webapp\",\"l\":\"vs_webapp\"}," \
                       "\"formatted\":false,\"svcReqL\":[{\"meth\":\"StationBoard\",\"req\":{"            \
                       "\"type\":\"DEP\",\"stbLoc\":{\"lid\":\"A=1@L=%s@\"},"                              \
                       "\"dirLoc\":{\"lid\":\"A=1@L=%s@\"},\"maxJny\":20}}]}"
#define WL_TT_URL_FMT "https://www.wienerlinien.at/ogd_routing/XML_DM_REQUEST?outputFormat=JSON"   \
                      "&type_dm=stopID&name_dm=%s&mode=direct&limit=100&useRealtime=1"              \
                      "&itdDate=%s&itdTime=%s&includedMeans=checkbox&inclMOT_2=on&inclMOT_4=on"
// ÖBB fallback: classic stboard.exe (no key; only reports deviations as real-time).
#define OEBB_URL_FMT  "https://fahrplan.oebb.at/bin/stboard.exe/dn?L=vs_scotty.vs_liveticker" \
                      "&evaId=%s&dirInput=%s&boardType=dep&start=yes&showJourneys=20"        \
                      "&additionalTime=0&outputMode=tickerDataOnly&productsFilter=1111111111111"

static SemaphoreHandle_t s_lock;
// Board data lives in PSRAM (allocated in transit_start): with line names and
// destinations it is ~30 KB, too much for scarce internal RAM.
static board_row_data_t *s_rows;
static transit_status_t s_status;

// Scratch data owned by the fetch task.
static board_row_data_t *s_tmp;
// Scheduled departures per WL row (fetch task only), appended behind the live ones.
static board_row_data_t *s_sched;

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} http_buf_t;

static http_buf_t s_body;

// --------------------------------------------------------------------------
// HTTP
// --------------------------------------------------------------------------

static esp_err_t on_http_event(esp_http_client_event_t *e)
{
    http_buf_t *b = e->user_data;
    if (e->event_id != HTTP_EVENT_ON_DATA || e->data_len <= 0) {
        return ESP_OK;
    }
    const size_t need = b->len + (size_t)e->data_len + 1;
    if (need > b->cap) {
        size_t cap = b->cap ? b->cap : 16 * 1024;
        while (cap < need) {
            cap *= 2;
        }
        if (cap > HTTP_MAX_BODY) {
            ESP_LOGE(TAG, "response too large");
            return ESP_FAIL;
        }
        char *p = heap_caps_realloc(b->data, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (p == NULL) {
            p = realloc(b->data, cap);
        }
        if (p == NULL) {
            return ESP_ERR_NO_MEM;
        }
        b->data = p;
        b->cap = cap;
    }
    memcpy(b->data + b->len, e->data, (size_t)e->data_len);
    b->len += (size_t)e->data_len;
    b->data[b->len] = '\0';
    return ESP_OK;
}

// GET, or POST with a JSON body when post_json is not NULL.
static bool http_request(const char *url, const char *post_json, http_buf_t *body)
{
    body->len = 0;
    esp_http_client_config_t cfg = {
        .url = url,
        .method = post_json ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .event_handler = on_http_event,
        .user_data = body,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
        .buffer_size = 4096,
        .user_agent = "esp-intercom/0.1",
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return false;
    }
    if (post_json) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, post_json, (int)strlen(post_json));
    }
    esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK || status != 200 || body->len == 0) {
        ESP_LOGW(TAG, "%s failed (%s, HTTP %d, %u bytes): %.80s", post_json ? "POST" : "GET",
                 esp_err_to_name(err), status, (unsigned)body->len, url);
        return false;
    }
    return true;
}

static bool http_get(const char *url, http_buf_t *body)
{
    return http_request(url, NULL, body);
}

// --------------------------------------------------------------------------
// Wiener Linien
// --------------------------------------------------------------------------

static void wl_on_dep(void *ctx, int rbl, const char *line, const char *towards, int64_t when, bool realtime,
                      int barrier_free)
{
    for (size_t r = 0; r < g_board_row_count && r < MAX_ROWS; r++) {
        const board_row_cfg_t *cfg = &g_board_rows[r];
        if (cfg->src != TRANSIT_SRC_WL || strcmp(cfg->line_match, line) != 0) {
            continue;
        }
        for (int d = 0; d < BOARD_DIRS; d++) {
            if (cfg->dir[d].wl_rbl == rbl) {
                board_dir_add(&s_tmp[r].dir[d], when, realtime, line, towards, barrier_free);
            }
        }
    }
}

static void wl_on_info(void *ctx, const char *line, const char *title, const char *text)
{
    int *alerts = ctx;
    for (size_t r = 0; r < g_board_row_count && r < MAX_ROWS; r++) {
        const board_row_cfg_t *cfg = &g_board_rows[r];
        if (cfg->src == TRANSIT_SRC_WL && strcmp(cfg->line_match, line) == 0) {
            board_alert_append(s_tmp[r].alert, sizeof(s_tmp[r].alert), board_alert_strip_line(text));
            ESP_LOGI(TAG, "WL disruption %s: %s", line, title);
            (*alerts)++;
        }
    }
}

static bool fetch_wl(void)
{
    char url[URL_MAX];
    size_t n = snprintf(url, sizeof(url), "%s", WL_URL_BASE);
    bool any = false;
    for (size_t r = 0; r < g_board_row_count && r < MAX_ROWS; r++) {
        if (g_board_rows[r].src != TRANSIT_SRC_WL) {
            continue;
        }
        for (int d = 0; d < BOARD_DIRS; d++) {
            n += snprintf(url + n, sizeof(url) - n, "%sstopId=%d", any ? "&" : "", g_board_rows[r].dir[d].wl_rbl);
            any = true;
        }
    }
    if (!any) {
        return true;
    }
    snprintf(url + n, sizeof(url) - n, "%s", WL_URL_INFO);

    if (!http_get(url, &s_body)) {
        return false;
    }
    memset(s_tmp, 0, sizeof(*s_tmp) * MAX_ROWS);
    int alerts = 0;
    const int deps = wl_parse_monitor(s_body.data, s_body.len, wl_on_dep, wl_on_info, &alerts);
    if (deps < 0) {
        ESP_LOGW(TAG, "WL: malformed response");
        return false;
    }
#if CONFIG_TRANSIT_MOCK_DISRUPTIONS
    // Testing: a disruption on U2 (warning triangle on the badge, banner in the detail view).
    for (size_t r = 0; r < g_board_row_count && r < MAX_ROWS && TRANSIT_MOCK_ENABLED(WL_ALERT); r++) {
        if (g_board_rows[r].src == TRANSIT_SRC_WL && strcmp(g_board_rows[r].line_match, "U2") == 0) {
            board_alert_append(s_tmp[r].alert, sizeof(s_tmp[r].alert),
                               "Unregelmäßige Intervalle in beiden Richtungen. Grund: Schadhaftes "
                               "Fahrzeug. (Test)");
        }
    }
#endif
    // Timetable departures after the last live one of each direction (overview only).
    for (size_t r = 0; r < g_board_row_count && r < MAX_ROWS; r++) {
        for (int d = 0; d < BOARD_DIRS; d++) {
            if (g_board_rows[r].src == TRANSIT_SRC_WL && g_board_rows[r].dir[d].wl_tt_dir) {
                board_dir_append_later(&s_tmp[r].dir[d], &s_sched[r].dir[d], time(NULL));
            }
#if CONFIG_TRANSIT_MOCK_DISRUPTIONS
            // Testing: towards Bruno-Marek-Allee only one departure, 60 minutes after the first
            // update (fixed from then on). The row shows "Nächste Abfahrt" and the time for the
            // first 10 minutes, then counts down from 50 (tap the O row for that direction).
            if (g_board_rows[r].src == TRANSIT_SRC_WL && strstr(g_board_rows[r].dir[d].label, "Bruno") &&
                TRANSIT_MOCK_ENABLED(SINGLE_DEP)) {
                static int64_t s_mock_at;  // set once
                if (s_mock_at == 0) {
                    s_mock_at = (int64_t)time(NULL) + 60 * 60;
                }
                board_dir_data_t *m = &s_tmp[r].dir[d];
                char line[BOARD_LINE_LEN];
                strlcpy(line, m->count ? m->deps[0].line : "O", sizeof(line));
                board_dir_clear(m);
                board_dir_add(m, s_mock_at, true, line, "Bruno-Marek-Allee", 1);
            }
#endif
        }
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (size_t r = 0; r < g_board_row_count && r < MAX_ROWS; r++) {
        if (g_board_rows[r].src == TRANSIT_SRC_WL) {
            s_rows[r] = s_tmp[r];
        }
    }
    s_status.wl_updated = time(NULL);
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "WL: %d departures (free internal %u KB, DMA largest block %u KB, PSRAM %u KB)", deps,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    return true;
}

// --------------------------------------------------------------------------
// ÖBB
// --------------------------------------------------------------------------

typedef struct {
    const char *via;
} oebb_ctx_t;

static int s_oebb_count;     // departures in the last update (all products), for the log
static int s_oebb_realtime;  // ... of which with live data
static int s_oebb_cancelled; // ... and cancelled
#if CONFIG_TRANSIT_MOCK_DISRUPTIONS
#define MOCK_NOTE " - MOCK: 2nd cancelled, 3rd +4 min; O to Bruno-Marek-Allee: one departure at start + 60 min; U2 disruption"
#else
#define MOCK_NOTE ""
#endif

static void oebb_on_dep(void *ctx, const char *product, const char *dest, int64_t when, bool realtime,
                        int delay_min, bool cancelled, int vehicle)
{
    const oebb_ctx_t *c = ctx;
    s_oebb_count++;
    s_oebb_realtime += realtime;
    s_oebb_cancelled += cancelled;
    for (size_t r = 0; r < g_board_row_count && r < MAX_ROWS; r++) {
        const board_row_cfg_t *cfg = &g_board_rows[r];
        if (cfg->src != TRANSIT_SRC_OEBB || !board_product_matches(product, cfg->line_match)) {
            continue;
        }
        for (int d = 0; d < BOARD_DIRS; d++) {
            if (cfg->dir[d].oebb_via && strcmp(cfg->dir[d].oebb_via, c->via) == 0) {
                char line[BOARD_LINE_LEN];
                board_short_line(product, line, sizeof(line));
                board_dep_t *dep = board_dir_add(&s_tmp[r].dir[d], when, realtime, line, dest, -1);
                if (dep) {
                    dep->vehicle = (uint8_t)vehicle;  // shown in the long-press overview
                    dep->delay = (int16_t)(delay_min > 0 ? delay_min : 0);  // early counts as on time
                    dep->cancelled = cancelled;
                }
            }
        }
    }
}

static bool fetch_oebb(void)
{
    // One request per distinct direction filter ("via" station).
    const char *done[MAX_ROWS * BOARD_DIRS];
    size_t done_n = 0;
    bool all_ok = true;
    bool any_ok = false;
    bool dir_ok[MAX_ROWS][BOARD_DIRS] = { 0 };

    memset(s_tmp, 0, sizeof(*s_tmp) * MAX_ROWS);
    s_oebb_count = s_oebb_realtime = s_oebb_cancelled = 0;
    for (size_t r = 0; r < g_board_row_count && r < MAX_ROWS; r++) {
        if (g_board_rows[r].src != TRANSIT_SRC_OEBB) {
            continue;
        }
        for (int d = 0; d < BOARD_DIRS; d++) {
            const char *via = g_board_rows[r].dir[d].oebb_via;
            if (via == NULL) {
                continue;
            }
            bool seen = false;
            for (size_t i = 0; i < done_n; i++) {
                seen |= strcmp(done[i], via) == 0;
            }
            if (seen) {
                continue;
            }
            done[done_n++] = via;

            oebb_ctx_t ctx = { .via = via };
            bool ok = false;
#if CONFIG_TRANSIT_OEBB_MGATE
            // Primary: mgate (live data incl. on-time trains). A parse error adds nothing, so
            // falling back below can't produce duplicates.
            char *req = malloc(768);
            if (req) {
                snprintf(req, 768, OEBB_MGATE_FMT, CONFIG_TRANSIT_OEBB_AID, g_board_oebb_station, via);
                ok = http_request(OEBB_MGATE_URL, req, &s_body) &&
                     oebb_parse_mgate(s_body.data, s_body.len, oebb_on_dep, &ctx) >= 0;
                free(req);
            }
            if (!ok) {
                ESP_LOGW(TAG, "OEBB mgate failed for %s - falling back to stboard.exe", via);
            }
#endif
            if (!ok) {
                char url[URL_MAX];
                snprintf(url, sizeof(url), OEBB_URL_FMT, g_board_oebb_station, via);
                ok = http_get(url, &s_body) && oebb_parse_stboard(s_body.data, s_body.len, oebb_on_dep, &ctx) >= 0;
            }
            all_ok &= ok;
            any_ok |= ok;
            if (!ok) {
                continue;
            }
            // Mark every row/direction served by this request as fresh.
            for (size_t r2 = 0; r2 < g_board_row_count && r2 < MAX_ROWS; r2++) {
                for (int d2 = 0; d2 < BOARD_DIRS; d2++) {
                    const char *v2 = g_board_rows[r2].dir[d2].oebb_via;
                    if (g_board_rows[r2].src == TRANSIT_SRC_OEBB && v2 && strcmp(v2, via) == 0) {
                        dir_ok[r2][d2] = true;
                    }
                }
            }
        }
    }
    if (done_n == 0) {
        return true;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (size_t r = 0; r < g_board_row_count && r < MAX_ROWS; r++) {
        for (int d = 0; d < BOARD_DIRS; d++) {
            if (dir_ok[r][d]) {
#if CONFIG_TRANSIT_MOCK_DISRUPTIONS
                // Testing: 2nd departure cancelled, 3rd 4 minutes late (menuconfig option).
                board_dir_data_t *m = &s_tmp[r].dir[d];
                if (m->count > 1 && TRANSIT_MOCK_ENABLED(CANCEL)) {
                    m->deps[1].cancelled = true;
                    m->deps[1].realtime = false;
                    m->deps[1].delay = 0;
                }
                if (m->count > 2 && !m->deps[2].cancelled && TRANSIT_MOCK_ENABLED(DELAY)) {
                    m->deps[2].when += 4 * 60;
                    m->deps[2].delay += 4;
                    m->deps[2].realtime = true;
                }
#endif
                // Fallback data has no train types: keep the ones the previous update had.
                board_dir_keep_vehicles(&s_tmp[r].dir[d], &s_rows[r].dir[d]);
                s_rows[r].dir[d] = s_tmp[r].dir[d];  // keep old data for failed directions
            }
        }
    }
    if (any_ok) {
        s_status.oebb_updated = time(NULL);
    }
    xSemaphoreGive(s_lock);
    if (any_ok) {
        ESP_LOGI(TAG, "OEBB: updated (%s), %d departures, %d live, %d cancelled%s",
                 all_ok ? "all directions" : "partial", s_oebb_count, s_oebb_realtime, s_oebb_cancelled,
                 MOCK_NOTE);
    }
    return all_ok;
}

// --------------------------------------------------------------------------
// WL timetable (EFA departure monitor)
// --------------------------------------------------------------------------

static void tt_on_dep(void *ctx, const char *line, char dir, const char *dest, int64_t when, bool realtime)
{
    for (size_t r = 0; r < g_board_row_count && r < MAX_ROWS; r++) {
        const board_row_cfg_t *cfg = &g_board_rows[r];
        if (cfg->src != TRANSIT_SRC_WL || strcmp(cfg->line_match, line) != 0) {
            continue;
        }
        for (int d = 0; d < BOARD_DIRS; d++) {
            if (cfg->dir[d].wl_tt_dir == dir) {
                board_dir_add(&s_sched[r].dir[d], when, realtime, line, dest, -1);
            }
        }
    }
}

static bool fetch_timetable(void)
{
    const time_t start = time(NULL) + SCHED_AHEAD_S;
    struct tm tm;
    localtime_r(&start, &tm);  // EFA wants Vienna local time (TZ is set at start-up)
    char date[12], hm[8], url[URL_MAX];
    strftime(date, sizeof(date), "%Y%m%d", &tm);
    strftime(hm, sizeof(hm), "%H%M", &tm);
    snprintf(url, sizeof(url), WL_TT_URL_FMT, g_board_wl_stop, date, hm);

    if (!http_get(url, &s_body)) {
        return false;
    }
    memset(s_sched, 0, sizeof(*s_sched) * MAX_ROWS);
    const int n = wl_parse_efa_dm(s_body.data, s_body.len, tt_on_dep, NULL);
    if (n < 0) {
        ESP_LOGW(TAG, "WL timetable: malformed response");
        return false;
    }
    ESP_LOGI(TAG, "WL timetable: %d departures from %s", n, hm);
    return true;
}

// --------------------------------------------------------------------------
// Task
// --------------------------------------------------------------------------

static void set_error(bool *flag, bool error)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *flag = error;
    xSemaphoreGive(s_lock);
}

static void transit_task(void *arg)
{
    int64_t next_wl = 0;
    int64_t next_oebb = 0;
    int64_t next_tt = 0;
    for (;;) {
        if (net_get_status().state != NET_STATE_CONNECTED || !net_time_synced()) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        const int64_t now = esp_timer_get_time() / 1000000;  // monotonic seconds
        if (now >= next_wl) {
            const bool ok = fetch_wl();
            set_error(&s_status.wl_error, !ok);
            next_wl = now + (ok ? WL_PERIOD_S : RETRY_PERIOD_S);
        }
        if (now >= next_oebb) {
            const bool ok = fetch_oebb();
            set_error(&s_status.oebb_error, !ok);
            next_oebb = now + (ok ? OEBB_PERIOD_S : RETRY_PERIOD_S);
        }
        if (now >= next_tt) {
            next_tt = now + (fetch_timetable() ? SCHED_PERIOD_S : SCHED_RETRY_S);
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

esp_err_t transit_start(void)
{
    cJSON_Hooks hooks = { .malloc_fn = cjson_psram_malloc, .free_fn = free };  // free() handles PSRAM too
    cJSON_InitHooks(&hooks);

    if (g_board_row_count > MAX_ROWS) {
        ESP_LOGW(TAG, "only the first %d board rows are used", MAX_ROWS);
    }
    s_rows = heap_caps_calloc(MAX_ROWS, sizeof(*s_rows), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_tmp = heap_caps_calloc(MAX_ROWS, sizeof(*s_tmp), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_sched = heap_caps_calloc(MAX_ROWS, sizeof(*s_sched), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_rows == NULL || s_tmp == NULL || s_sched == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(transit_task, "transit", 12 * 1024, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void transit_snapshot(board_row_data_t *rows, size_t max_rows, transit_status_t *status)
{
    const size_t n = g_board_row_count < max_rows ? g_board_row_count : max_rows;
    if (s_lock == NULL) {
        memset(rows, 0, n * sizeof(*rows));
        memset(status, 0, sizeof(*status));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(rows, s_rows, (n < MAX_ROWS ? n : MAX_ROWS) * sizeof(*rows));
    *status = s_status;
    xSemaphoreGive(s_lock);
}
