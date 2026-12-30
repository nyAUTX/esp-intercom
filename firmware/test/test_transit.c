// Host-side tests for the transit parsers and board model.
// Build + run: test/run_tests.sh
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "transit_parse.h"
#include "vienna_time.h"
#include "ambient_calc.h"
#include "ambient_adapt.h"
#include "mdi_icons.h"
#include "ota.h"
#include "http_date.h"
#include "ha_button.h"
#include "fermax_relay.h"
#include "dir_reset.h"

static int g_failures;
static int g_checks;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_failures++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                                        \
    } while (0)

#define CHECK_EQ_I64(a, b)                                                                       \
    do {                                                                                         \
        g_checks++;                                                                              \
        long long _a = (long long)(a), _b = (long long)(b);                                      \
        if (_a != _b) {                                                                          \
            g_failures++;                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, _a, _b); \
        }                                                                                        \
    } while (0)

static char *read_file(const char *dir, const char *name, size_t *len)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        exit(2);
    }
    buf[n] = '\0';
    fclose(f);
    *len = (size_t)n;
    return buf;
}

// --- time -------------------------------------------------------------------

static void test_time(void)
{
    CHECK_EQ_I64(vt_utc_from_civil(2027, 1, 1, 0, 0, 0), 1798761600);
    CHECK_EQ_I64(vt_vienna_to_utc(2026, 11, 28, 16, 38), 1795880280);  // CET
    CHECK_EQ_I64(vt_vienna_to_utc(2026, 7, 1, 12, 0), 1782900000);     // CEST
    CHECK_EQ_I64(vt_vienna_to_utc(2026, 3, 29, 1, 30), 1774744200);    // before spring switch
    CHECK_EQ_I64(vt_vienna_to_utc(2026, 3, 29, 3, 30), 1774747800);    // after spring switch
    CHECK_EQ_I64(vt_vienna_to_utc(2026, 10, 25, 1, 30), 1792884600);   // still CEST
    CHECK_EQ_I64(vt_vienna_to_utc(2026, 10, 25, 3, 30), 1792895400);   // CET again

    int64_t t = 0;
    CHECK(vt_parse_iso8601("2026-11-28T15:50:25.000+0100", &t));
    CHECK_EQ_I64(t, 1795877425);
    CHECK(vt_parse_iso8601("2026-11-28T14:50:25Z", &t));
    CHECK_EQ_I64(t, 1795877425);
    CHECK(vt_parse_iso8601("2026-11-28T16:50:25+02:00", &t));
    CHECK_EQ_I64(t, 1795877425);
    CHECK(!vt_parse_iso8601("garbage", &t));
    CHECK(!vt_parse_iso8601("2026-11-28T15:50:25", &t));  // offset required
}

// --- board model ------------------------------------------------------------

static void test_board_merge(void)
{
    // Timetable departures are only appended after the last live one (+60 s), no duplicates.
    const int64_t now = 1795000000;
    board_dir_data_t live, sched;
    board_dir_clear(&live);
    board_dir_clear(&sched);
    for (int m = 6; m <= 60; m += 9) {  // live: 6, 15, ..., 60 min
        board_dir_add(&live, now + m * 60, true, "O", "Raxstraße", 0);
    }
    for (int m = 50; m <= 120; m += 10) {  // timetable: 50 ... 120 min (50, 60 overlap)
        board_dir_add(&sched, now + m * 60 + 20, false, "O", "Raxstraße", -1);
    }
    const int added = board_dir_append_later(&live, &sched, now);
    CHECK(added == 6);                      // 70, 80, ..., 120
    CHECK(live.count == 7 + 6);
    CHECK(live.deps[7].realtime == false);  // first timetable entry follows the last live one
    CHECK_EQ_I64(live.deps[7].when, now + 70 * 60 + 20);
    for (int i = 1; i < live.count; i++) {
        CHECK(live.deps[i].when > live.deps[i - 1].when);
    }

    // No live data (e.g. at night): timetable from now on.
    board_dir_clear(&live);
    CHECK(board_dir_append_later(&live, &sched, now + 55 * 60) == 7);  // 60 ... 120

    // Cancelled trains: not in the row times, but in the detail list.
    board_dir_data_t cx;
    board_dir_clear(&cx);
    board_dir_add(&cx, now + 8 * 60, true, "S1", "Wien Floridsdorf", -1);
    board_dep_t *gone = board_dir_add(&cx, now + 12 * 60, false, "S2", "Mistelbach", -1);
    gone->cancelled = true;
    board_dir_add(&cx, now + 20 * 60, true, "S3", "Hollabrunn", -1);
    const board_dep_t *pick[4];
    CHECK(board_next_deps(&cx, now, 5, pick, 4) == 2);
    CHECK(pick[0]->when == now + 8 * 60 && pick[1]->when == now + 20 * 60);
    int mins[4];
    bool rtf[4];
    CHECK(board_next(&cx, now, 5, mins, rtf, 4) == 2);
    CHECK(board_detail_deps(&cx, now, pick, 4) == 3);
    CHECK(pick[1]->cancelled);

    // Train types survive a fallback update (no types): matched by line + planned time.
    board_dir_data_t old, fresh;
    board_dir_clear(&old);
    board_dir_clear(&fresh);
    board_dep_t *o = board_dir_add(&old, now + 10 * 60, true, "S1", "Wien Floridsdorf", -1);
    o->vehicle = 2;
    o = board_dir_add(&old, now + 25 * 60, true, "S2", "Mistelbach/Zaya", -1);  // 3 min late
    o->vehicle = 1;
    o->delay = 3;
    board_dir_add(&fresh, now + 10 * 60 + 30, true, "S1", "Floridsdorf", -1);       // same train
    board_dep_t *f = board_dir_add(&fresh, now + 27 * 60, true, "S2", "Mistelbach", -1);
    f->delay = 5;                                                                  // later still
    board_dir_add(&fresh, now + 10 * 60, true, "S3", "Hollabrunn", -1);           // other line
    board_dir_add(&fresh, now + 40 * 60, true, "S1", "Gänserndorf", -1);          // not in old
    CHECK(board_dir_keep_vehicles(&fresh, &old) == 2);
    for (int i = 0; i < fresh.count; i++) {
        const board_dep_t *d = &fresh.deps[i];
        const int want = strcmp(d->line, "S3") == 0 || d->when == now + 40 * 60 ? 0
                         : strcmp(d->line, "S1") == 0                          ? 2
                                                                               : 1;
        CHECK(d->vehicle == want);
    }
}

static void test_board(void)
{
    board_dir_data_t d;
    board_dir_clear(&d);
    const int64_t now = 1000000;
    // Insert out of order, including one too soon (3 min).
    board_dir_add(&d, now + 14 * 60 + 30, true, "S3", "Hollabrunn", 1);
    board_dir_add(&d, now + 3 * 60, true, "S1", "Too soon", 1);
    board_dir_add(&d, now + 6 * 60, false, "S2", "Mistelbach/Zaya", 1);
    board_dir_add(&d, now + 10 * 60, true, "S1", "Gaenserndorf", 1);
    board_dir_add(&d, now + 20 * 60, true, NULL, NULL, 1);
    CHECK(d.count == 5);
    for (int i = 1; i < d.count; i++) {
        CHECK(d.deps[i - 1].when <= d.deps[i].when);
    }

    int mins[BOARD_SHOW_DEPS];
    bool rt[BOARD_SHOW_DEPS];
    int n = board_next(&d, now, 5, mins, rt, BOARD_SHOW_DEPS);
    CHECK(n == 3);
    CHECK(mins[0] == 6 && !rt[0]);
    CHECK(mins[1] == 10 && rt[1]);
    CHECK(mins[2] == 14);  // 14:30 rounds down

    // Detail overview: same filter, keeps line + destination, NULLs become "".
    const board_dep_t *det[BOARD_DETAIL_DEPS];
    n = board_next_deps(&d, now, 5, det, BOARD_DETAIL_DEPS);
    CHECK(n == 4);
    CHECK(strcmp(det[0]->line, "S2") == 0 && strcmp(det[0]->dest, "Mistelbach/Zaya") == 0);
    CHECK(strcmp(det[2]->line, "S3") == 0 && strcmp(det[2]->dest, "Hollabrunn") == 0);
    CHECK(det[3]->line[0] == 0 && det[3]->dest[0] == 0);
    CHECK(det[0]->barrier_free == 1);

    // Long names are truncated safely.
    board_dir_clear(&d);
    board_dir_add(&d, now + 600, true, "TOOLONGLINE", "A destination name that is much longer than forty bytes", 1);
    CHECK(strlen(d.deps[0].line) == BOARD_LINE_LEN - 1);
    CHECK(strlen(d.deps[0].dest) == BOARD_DEST_LEN - 1);

    // Row filter vs. overview: REX in the data, row shows S only.
    board_dir_clear(&d);
    board_dir_add(&d, now + 6 * 60, true, "REX2", "Laa/Thaya", -1);
    board_dir_add(&d, now + 8 * 60, true, "S1", "Floridsdorf", -1);
    CHECK(board_next_deps_prefix(&d, now, 5, "S", det, BOARD_DETAIL_DEPS) == 1);
    CHECK(strcmp(det[0]->line, "S1") == 0);
    CHECK(board_next_deps_prefix(&d, now, 5, NULL, det, BOARD_DETAIL_DEPS) == 2);
    CHECK(board_product_matches("S 3", "S |REX "));
    CHECK(board_product_matches("REX 2", "S |REX "));
    CHECK(!board_product_matches("Tram O", "S |REX "));
    CHECK(!board_product_matches("RJX 65", "S |REX "));
    // Airport detection: by line or by destination.
    board_dep_t ap = { .line = "S7", .dest = "Wolfsthal" };
    CHECK(board_dep_to_airport(&ap, "S7|REX7"));
    board_dep_t ap2 = { .line = "RJX", .dest = "Flughafen Wien" };
    CHECK(board_dep_to_airport(&ap2, NULL));
    board_dep_t ap3 = { .line = "S2", .dest = "Mistelbach/Zaya" };
    CHECK(!board_dep_to_airport(&ap3, "S7|REX7"));

    // Destination-label lines use the short line names.
    CHECK(board_product_matches("S7", "S7|REX7"));
    CHECK(board_product_matches("REX7", "S7|REX7"));
    CHECK(!board_product_matches("S1", "S7|REX7"));
    CHECK(!board_product_matches("REX2", "S7|REX7"));

    char shortl[BOARD_LINE_LEN];
    board_short_line("S 3", shortl, sizeof(shortl));
    CHECK(strcmp(shortl, "S3") == 0);
    board_short_line("REX 2", shortl, sizeof(shortl));
    CHECK(strcmp(shortl, "REX2") == 0);

    // Exactly 5:00 away is shown, 4:59 is not.
    board_dir_clear(&d);
    board_dir_add(&d, now + 5 * 60 - 1, true, "U1", "Oberlaa", 1);
    board_dir_add(&d, now + 5 * 60, true, "U1", "Alaudagasse", 1);
    n = board_next(&d, now, 5, mins, rt, BOARD_SHOW_DEPS);
    CHECK(n == 1 && mins[0] == 5);

    // Overflow keeps the earliest BOARD_MAX_DEPS.
    board_dir_clear(&d);
    for (int i = BOARD_MAX_DEPS + 5; i > 0; i--) {
        board_dir_add(&d, now + i * 60, true, "X", "Y", 1);
    }
    CHECK(d.count == BOARD_MAX_DEPS);
    CHECK(d.deps[0].when == now + 60);
    CHECK(d.deps[BOARD_MAX_DEPS - 1].when == now + BOARD_MAX_DEPS * 60);
}

// --- Wiener Linien ----------------------------------------------------------

typedef struct {
    board_row_data_t rows[8];
    int total;
    int empty_towards;
    int bf_yes, bf_no, bf_unknown;
} collect_t;

static void wl_collect(void *ctx, int rbl, const char *line, const char *towards, int64_t when, bool realtime,
                       int barrier_free)
{
    collect_t *c = ctx;
    c->total++;
    c->bf_yes += barrier_free == 1;
    c->bf_no += barrier_free == 0;
    c->bf_unknown += barrier_free < 0;
    if (towards[0] == 0) {
        c->empty_towards++;
    }
    for (size_t r = 0; r < g_board_row_count; r++) {
        const board_row_cfg_t *cfg = &g_board_rows[r];
        if (cfg->src != TRANSIT_SRC_WL || strcmp(cfg->line_match, line) != 0) {
            continue;
        }
        for (int d = 0; d < BOARD_DIRS; d++) {
            if (cfg->dir[d].wl_rbl == rbl) {
                board_dir_add(&c->rows[r].dir[d], when, realtime, line, towards, barrier_free);
            }
        }
    }
}

// Disruptions: captured 2026-11-30 ~19:30 CET with "U1: Schadhaftes Fahrzeug" active.
typedef struct {
    int  count;
    char line[8];
    char title[64];
    char text[256];
} info_t;

static void info_collect(void *ctx, const char *line, const char *title, const char *text)
{
    info_t *i = ctx;
    i->count++;
    snprintf(i->line, sizeof(i->line), "%s", line);
    snprintf(i->title, sizeof(i->title), "%s", title);
    snprintf(i->text, sizeof(i->text), "%s", text);
}

static void dep_ignore(void *ctx, int rbl, const char *line, const char *towards, int64_t when, bool realtime,
                       int barrier_free)
{
    (void)ctx, (void)rbl, (void)line, (void)towards, (void)when, (void)realtime, (void)barrier_free;
}

static void test_wl_traffic_info(const char *fixtures)
{
    size_t len;
    char *json = read_file(fixtures, "wl_traffic_info.json", &len);
    info_t i;
    memset(&i, 0, sizeof(i));
    CHECK(wl_parse_monitor(json, len, dep_ignore, info_collect, &i) > 0);
    CHECK(i.count == 1);
    CHECK(strcmp(i.line, "U1") == 0);
    CHECK(strcmp(i.title, "U1: Schadhaftes Fahrzeug") == 0);
    CHECK(strncmp(i.text, "Linie U1: Nach einer Fahrtbehinderung", 37) == 0);
    printf("  WL disruption: %s -> %s\n", i.line, i.text);
    free(json);

    // Inactive and elevator notices are skipped; without a description the title is used.
    const char *mini = "{\"data\":{\"monitors\":[],\"trafficInfos\":["
                       "{\"status\":\"inactive\",\"title\":\"x\",\"relatedLines\":[\"U2\"]},"
                       "{\"refTrafficInfoCategoryId\":3,\"title\":\"Aufzug\",\"relatedLines\":[\"U2\"]},"
                       "{\"title\":\"U2: Polizeieinsatz\",\"relatedLines\":[\"U2\",\"O\"]}]}}";
    memset(&i, 0, sizeof(i));
    CHECK(wl_parse_monitor(mini, strlen(mini), dep_ignore, info_collect, &i) == 0);
    CHECK(i.count == 2);  // U2 and O
    CHECK(strcmp(i.line, "O") == 0 && strcmp(i.text, "U2: Polizeieinsatz") == 0);

    // "Linie U1: " is dropped from the displayed text; anything else stays.
    CHECK(strcmp(board_alert_strip_line("Linie U1: Nach einer Fahrtbehinderung"), "Nach einer Fahrtbehinderung") == 0);
    CHECK(strcmp(board_alert_strip_line("Linie O:Umleitung"), "Umleitung") == 0);
    CHECK(strcmp(board_alert_strip_line("Linie U2 fährt nicht"), "Linie U2 fährt nicht") == 0);
    CHECK(strcmp(board_alert_strip_line("U1: Schadhaftes Fahrzeug"), "U1: Schadhaftes Fahrzeug") == 0);
    CHECK(strcmp(board_alert_strip_line("Linie U1:"), "Linie U1:") == 0);  // nothing left: keep it

    // Joining several texts: separator, no duplicates, cut at a UTF-8 boundary.
    char a[24] = "";
    board_alert_append(a, sizeof(a), "Eins");
    board_alert_append(a, sizeof(a), "Eins");
    CHECK(strcmp(a, "Eins") == 0);
    board_alert_append(a, sizeof(a), "Zwei");
    CHECK(strcmp(a, "Eins  +++  Zwei") == 0);
    board_alert_append(a, sizeof(a), "\xC3\xA4\xC3\xA4\xC3\xA4\xC3\xA4");  // "ääää": no room left, dropped
    CHECK(strcmp(a, "Eins  +++  Zwei") == 0);
    char b[8] = "";
    board_alert_append(b, sizeof(b), "ab\xC3\xA4\xC3\xA4\xC3\xA4");  // 8 bytes into 7: "abää" (6)
    CHECK(strcmp(b, "ab\xC3\xA4\xC3\xA4") == 0);
}

static void test_wl(const char *fixtures)
{
    size_t len;
    char *json = read_file(fixtures, "wl_praterstern.json", &len);
    collect_t c;
    memset(&c, 0, sizeof(c));
    const int n = wl_parse_monitor(json, len, wl_collect, NULL, &c);
    CHECK(n > 0);
    CHECK(n == c.total);
    CHECK(c.empty_towards == 0);  // every departure has a destination
    CHECK(c.bf_unknown == 0);     // WL always reports accessibility
    CHECK(c.bf_yes > 0);
    CHECK(c.bf_no > 0);           // old U1 trains (foldingRamp=false) must get a dot, not a line
    printf("  WL: %d departures (%d accessible, %d not), first U2 -> %s\n", n, c.bf_yes, c.bf_no,
           c.rows[0].dir[0].deps[0].dest);

    for (size_t r = 0; r < g_board_row_count; r++) {
        if (g_board_rows[r].src != TRANSIT_SRC_WL) {
            continue;
        }
        for (int d = 0; d < BOARD_DIRS; d++) {
            const board_dir_data_t *dd = &c.rows[r].dir[d];
            printf("    %-3s -> %-18s %2d deps\n", g_board_rows[r].badge, g_board_rows[r].dir[d].label, dd->count);
            CHECK(dd->count > 0);
            for (int i = 1; i < dd->count; i++) {
                CHECK(dd->deps[i - 1].when <= dd->deps[i].when);
            }
            // Captured 2026-11-28 ~16:38 CET: everything must be on that evening.
            CHECK(dd->count == 0 || (dd->deps[0].when > 1795870000 && dd->deps[0].when < 1795900000));
        }
    }

    CHECK(wl_parse_monitor("{\"data\":{}}", 11, wl_collect, NULL, &c) == -1);
    CHECK(wl_parse_monitor("not json", 8, wl_collect, NULL, &c) == -1);
    free(json);
}

// --- ÖBB --------------------------------------------------------------------

typedef struct {
    int s_bahn;
    int other;
    int realtime;
    int cancelled;
    int64_t first;
    char first_dest[96];
    bool dest_ascii_ok;
} oebb_collect_t;

static void oebb_collect(void *ctx, const char *product, const char *dest, int64_t when, bool realtime,
                         int delay_min, bool cancelled, int vehicle)
{
    CHECK(realtime || delay_min == 0);
    CHECK(!cancelled || (!realtime && delay_min == 0));  // cancelled: planned time only
    CHECK(vehicle == OEBB_VEHICLE_UNKNOWN);  // stboard has no remarks
    oebb_collect_t *c = ctx;
    if (cancelled) {
        c->cancelled++;
    } else if (strncmp(product, "S ", 2) == 0) {
        if (c->s_bahn == 0) {
            c->first = when;
            snprintf(c->first_dest, sizeof(c->first_dest), "%s", dest);
        }
        c->s_bahn++;
    } else {
        c->other++;
    }
    c->realtime += realtime;
    if (strchr(dest, '<') || strchr(dest, '&')) {
        c->dest_ascii_ok = false;  // tags/entities must be gone
    }
}

static void test_oebb(const char *fixtures)
{
    size_t len;
    char *body = read_file(fixtures, "oebb_praterstern_north.txt", &len);
    oebb_collect_t c = { .dest_ascii_ok = true };
    int n = oebb_parse_stboard(body, len, oebb_collect, &c);
    printf("  OEBB north: %d departures (%d S-Bahn, %d other, %d real-time), first S to %s\n",
           n, c.s_bahn, c.other, c.realtime, c.first_dest);
    CHECK(n > 0);
    CHECK(c.s_bahn > 0);
    CHECK(c.dest_ascii_ok);
    CHECK(c.first > 1795870000 && c.first < 1795900000);
    free(body);

    body = read_file(fixtures, "oebb_praterstern_south.txt", &len);
    memset(&c, 0, sizeof(c));
    c.dest_ascii_ok = true;
    n = oebb_parse_stboard(body, len, oebb_collect, &c);
    printf("  OEBB south: %d departures (%d S-Bahn) - Stammstrecke closed\n", n, c.s_bahn);
    CHECK(n >= 0);
    CHECK(c.s_bahn == 0);
    CHECK(c.dest_ascii_ok);
    free(body);

    // Latin-1 + entity + tag handling, real-time and cancellation.
    const char *synthetic =
        "journeysObj = {\"journey\":["
        "{\"ti\":\"23:58\",\"da\":\"28.11.2026\",\"pr\":\"S 1\",\"st\":\"<b>G\xE4nserndorf</b>\",\"rt\":false},"
        "{\"ti\":\"23:59\",\"da\":\"28.11.2026\",\"pr\":\"S 2\",\"st\":\"Wiedner G&#252;rtel &amp; Co\","
        "\"rt\":{\"status\":null,\"dlm\":\"3\",\"dlt\":\"00:02\",\"dld\":\"29.11.2026\"}},"
        "{\"ti\":\"23:59\",\"da\":\"28.11.2026\",\"pr\":\"S 3\",\"st\":\"X\",\"rt\":{\"status\":\"Ausfall\"}}"
        "],\"maxJ\":3}\n";
    memset(&c, 0, sizeof(c));
    c.dest_ascii_ok = true;
    n = oebb_parse_stboard(synthetic, strlen(synthetic), oebb_collect, &c);
    CHECK(n == 3);                 // the cancelled train is reported too ...
    CHECK(c.cancelled == 1);       // ... flagged as cancelled
    CHECK(c.realtime == 1);
    CHECK(strcmp(c.first_dest, "G\xC3\xA4nserndorf") == 0);  // UTF-8 "Gänserndorf"
    CHECK_EQ_I64(c.first, vt_vienna_to_utc(2026, 11, 28, 23, 58));

    char out[64];
    oebb_clean_text("Wiedner G&#252;rtel &amp; Co", 28, out, sizeof(out));
    CHECK(strcmp(out, "Wiedner G\xC3\xBCrtel & Co") == 0);
    oebb_clean_text("<b>Wien</b> Mitte", 17, out, sizeof(out));
    CHECK(strcmp(out, "Wien Mitte") == 0);
    oebb_clean_text("abcdef", 6, out, 4);
    CHECK(strcmp(out, "abc") == 0);

    CHECK(oebb_parse_stboard("no json here", 12, oebb_collect, &c) == -1);
}

// --- ÖBB mgate --------------------------------------------------------------------

typedef struct {
    int total, sbahn, rex, other, realtime;
    int doppelstock, desiro;
    int delayed, max_delay;
    int cancelled;
    int64_t first;
    char first_line[16];
    char first_dest[96];
} mgate_collect_t;

static void mgate_collect(void *ctx, const char *product, const char *dest, int64_t when, bool realtime,
                          int delay_min, bool cancelled, int vehicle)
{
    mgate_collect_t *c = ctx;
    CHECK(!cancelled || (!realtime && delay_min == 0));  // cancelled: planned time only
    if (cancelled) {
        c->cancelled++;
        return;
    }
    c->delayed += delay_min > 0;
    c->max_delay = delay_min > c->max_delay ? delay_min : c->max_delay;
    c->doppelstock += vehicle == OEBB_VEHICLE_CITYJET_DOPPELSTOCK;
    c->desiro += vehicle == OEBB_VEHICLE_CITYJET_DESIRO;
    if (c->total == 0) {
        c->first = when;
        snprintf(c->first_line, sizeof(c->first_line), "%s", product);
        snprintf(c->first_dest, sizeof(c->first_dest), "%s", dest);
    }
    c->total++;
    if (strncmp(product, "S ", 2) == 0) {
        c->sbahn++;
    } else if (strncmp(product, "REX ", 4) == 0) {
        c->rex++;
    } else {
        c->other++;
    }
    c->realtime += realtime;
}

static void test_oebb_mgate(const char *fixtures)
{
    size_t len;
    char *json = read_file(fixtures, "oebb_mgate_north.json", &len);
    mgate_collect_t c;
    memset(&c, 0, sizeof(c));
    int n = oebb_parse_mgate(json, len, mgate_collect, &c);
    printf("  OEBB mgate north: %d departures (%d S-Bahn, %d REX, %d other), %d live (dTimeR)\n",
           n, c.sbahn, c.rex, c.other, c.realtime);
    CHECK(n == 20);
    CHECK(c.sbahn > 0 && c.rex > 0);
    CHECK(c.realtime == 18);  // captured 2026-11-29 10:42: 18 of 20 with dTimeR
    // Train type from the remarks: "HD" Ruhezone = double-deck Cityjet, else Desiro ML.
    printf("  OEBB mgate north: %d double-deck Cityjet, %d Cityjet Desiro ML\n", c.doppelstock, c.desiro);
    CHECK(c.doppelstock == 2 && c.desiro == 18);
    printf("  OEBB mgate north: %d delayed (max +%d min)\n", c.delayed, c.max_delay);
    CHECK(c.delayed == 0 && c.max_delay == 0);  // captured on a punctual morning
    CHECK(strcmp(c.first_line, "S 1") == 0);
    CHECK(strcmp(c.first_dest, "Wien Floridsdorf") == 0);
    CHECK_EQ_I64(c.first, vt_utc_from_civil(2026, 11, 29, 9, 44, 0));  // 10:44 CET
    free(json);

    json = read_file(fixtures, "oebb_mgate_south.json", &len);
    memset(&c, 0, sizeof(c));
    n = oebb_parse_mgate(json, len, mgate_collect, &c);
    printf("  OEBB mgate south: %d departures (%d S-Bahn running, %d cancelled) - Stammstrecke closed\n", n,
           c.sbahn, c.cancelled);
    CHECK(n > 0);
    CHECK(c.sbahn == 0 && c.rex == 0);
    CHECK(c.cancelled == 0);  // "isPartCncl" (partly cancelled run, still departs here) is not dCncl
    free(json);

    // Synthetic: on-time live train, timetable-only train, cancelled train, after midnight.
    const char *synthetic =
        "{\"svcResL\":[{\"err\":\"OK\",\"res\":{\"common\":{\"prodL\":["
        "{\"name\":\"S 7 (Zug-Nr. 1)\",\"nameS\":\"S 7\"},{\"name\":\"REX 7\",\"nameS\":\"REX 7\"}]},"
        "\"jnyL\":["
        "{\"date\":\"20261129\",\"dirTxt\":\"Flughafen Wien\",\"prodX\":0,"
        "\"stbStop\":{\"dTimeS\":\"235800\",\"dTimeR\":\"235800\",\"dTZOffset\":60}},"
        "{\"date\":\"20261129\",\"dirTxt\":\"Wolfsthal\",\"prodX\":1,"
        "\"stbStop\":{\"dTimeS\":\"01003000\",\"dTZOffset\":60}},"
        "{\"date\":\"20261129\",\"dirTxt\":\"X\",\"prodX\":0,"
        "\"stbStop\":{\"dTimeS\":\"235900\",\"dCncl\":true}},"
        "{\"date\":\"20261129\",\"dirTxt\":\"Laa/Thaya\",\"prodX\":1,"
        "\"stbStop\":{\"dTimeS\":\"235500\",\"dTimeR\":\"01000400\",\"dTZOffset\":60}}"
        "]}}]}";
    memset(&c, 0, sizeof(c));
    n = oebb_parse_mgate(synthetic, strlen(synthetic), mgate_collect, &c);
    CHECK(n == 4);                       // the cancelled train is reported too ...
    CHECK(c.cancelled == 1);             // ... flagged as cancelled
    CHECK(c.realtime == 2);              // dTimeR present = live, even when on time
    CHECK(c.delayed == 1 && c.max_delay == 9);  // 23:55 -> 00:04 next day = +9 min
    CHECK(strcmp(c.first_line, "S 7") == 0 && strcmp(c.first_dest, "Flughafen Wien") == 0);
    CHECK_EQ_I64(c.first, vt_utc_from_civil(2026, 11, 29, 22, 58, 0));

    // Error answer (e.g. changed client ID) -> -1 so the caller can fall back to stboard.
    const char *error = "{\"svcResL\":[{\"err\":\"AUTH\",\"errTxt\":\"invalid aid\"}]}";
    CHECK(oebb_parse_mgate(error, strlen(error), mgate_collect, &c) == -1);
    CHECK(oebb_parse_mgate("garbage", 7, mgate_collect, &c) == -1);
}

// --- ambient light ------------------------------------------------------------

static int approx(float a, float b, float tol)
{
    return a > b - tol && a < b + tol;
}

static void test_ambient(void)
{
    // Conversion: 100 ms integration, gain x2 -> 0.0336 lx/count; gain x1/8 -> 0.5376 lx/count.
    CHECK(approx(veml7700_lux(1000, VEML_MODE_HIGH), 33.6f, 0.01f));
    CHECK(approx(veml7700_lux(1000, VEML_MODE_LOW), 537.6f, 0.1f));
    CHECK(veml7700_lux(0, VEML_MODE_HIGH) == 0.0f);
    CHECK(veml7700_lux(20000, VEML_MODE_LOW) > 20000 * 0.5376f);  // correction raises high values

    // Config register: gain bits 12:11, IT 100 ms, powered on.
    CHECK(veml7700_conf(VEML_MODE_HIGH) == 0x0800);
    CHECK(veml7700_conf(VEML_MODE_LOW) == 0x1000);

    // Auto-range with hysteresis.
    CHECK(veml7700_next_mode(VEML_MODE_HIGH, 61000) == VEML_MODE_LOW);
    CHECK(veml7700_next_mode(VEML_MODE_HIGH, 30000) == VEML_MODE_HIGH);
    CHECK(veml7700_next_mode(VEML_MODE_LOW, 2000) == VEML_MODE_HIGH);
    CHECK(veml7700_next_mode(VEML_MODE_LOW, 5000) == VEML_MODE_LOW);

    // Brightness curve: endpoints, mid points, monotonic, always 1..100.
    CHECK(ambient_brightness_for_lux(0) == 1);
    CHECK(ambient_brightness_for_lux(10) == 8);
    CHECK(ambient_brightness_for_lux(200) == 40);
    CHECK(ambient_brightness_for_lux(5000) == 100);
    int prev = 0;
    for (float lux = 0; lux < 4000; lux = lux * 1.2f + 0.5f) {
        const int pct = ambient_brightness_for_lux(lux);
        CHECK(pct >= prev && pct >= 1 && pct <= 100);
        prev = pct;
    }

    // Smoothing steps.
    CHECK(ambient_brightness_step(10, 50, 3) == 13);
    CHECK(ambient_brightness_step(50, 10, 3) == 47);
    CHECK(ambient_brightness_step(10, 12, 3) == 12);

    // Ramp: fast while far away, never overshoots, 60 -> 5 % in about 3 s (40 ms steps).
    float pos = 60;
    int ms = 0;
    while (pos != 5 && ms < 20000) {
        const float next = ambient_ramp(pos, 5, 40);
        CHECK(next <= pos && next >= 5);
        pos = next;
        ms += 40;
    }
    CHECK(pos == 5);
    CHECK(ms >= 1500 && ms <= 3500);
    CHECK(ambient_ramp(10, 10.1f, 40) == 10.1f);       // close: lands exactly, no overshoot
    CHECK(ambient_ramp(10, 50, 40) > 10.5f);           // far: big step
    CHECK(ambient_ramp(50, 10, 40) < 49.5f);
}

/** Feed the same light for ms milliseconds in 1 s ticks; returns the last target. */
static int adapt_run(adapt_t *a, float lux, uint32_t ms)
{
    int t = -1;
    for (uint32_t done = 0; done < ms; done += 1000) {
        t = adapt_update(a, lux, 1000);
    }
    return t;
}

static void test_adapt(void)
{
    adapt_t a;
    adapt_init(&a, NULL);

    // Nothing learned: the built-in curve; no reading yet: no target.
    for (float lux = 0; lux < 20000; lux = lux * 1.5f + 1) {
        CHECK(abs(adapt_curve_pct(&a.curve, lux) - ambient_brightness_for_lux(lux)) <= 1);
    }
    CHECK(!adapt_curve_learned(&a.curve));
    CHECK(adapt_update(&a, -1, 1000) == -1);
    CHECK(adapt_update(&a, 200, 1000) == 40);

    // Hysteresis: small changes do nothing; brighter after 2 s, darker only after 10 s.
    CHECK(adapt_run(&a, 220, 60000) == 40);             // +10 %
    CHECK(adapt_run(&a, 400, 1000) == 40);              // brighter, 1 s
    CHECK(adapt_run(&a, 400, 1000) == ambient_brightness_for_lux(400));
    const int at400 = ambient_brightness_for_lux(400);
    CHECK(adapt_run(&a, 200, 9000) == at400);           // darker, 9 s
    CHECK(adapt_run(&a, 200, 1000) == 40);
    CHECK(adapt_run(&a, 2000, 1000) == 40);             // a short flash of light: no change
    CHECK(adapt_run(&a, 200, 5000) == 40);

    // Lights off (light down to less than a quarter): darker after 2 s, not 10 s.
    CHECK(adapt_run(&a, 20, 1000) == 40);
    CHECK(adapt_run(&a, 20, 1000) == ambient_brightness_for_lux(20));
    // A smaller drop (half) still waits 10 s.
    adapt_run(&a, 200, 2000);
    CHECK(a.target == 40);
    CHECK(adapt_run(&a, 100, 9000) == 40);
    CHECK(adapt_run(&a, 100, 1000) == ambient_brightness_for_lux(100));

    // Manual adjustment: held while the light stays about the same, also for a long time.
    adapt_init(&a, NULL);
    adapt_run(&a, 50, 1000);
    CHECK(a.target == 20);
    adapt_user_set(&a, 50, 10);
    CHECK(adapt_curve_learned(&a.curve));
    CHECK(adapt_run(&a, 50, 3600 * 1000) == 10);
    CHECK(adapt_run(&a, 70, 60000) == 10);              // within the hold band (x1.6)
    CHECK(adapt_run(&a, 35, 60000) == 10);
    // The curve now passes through the chosen value there ...
    CHECK(abs(adapt_curve_pct(&a.curve, 50) - 10) <= 1);
    // ... is darker around it, but unchanged far away and still monotonic.
    CHECK(adapt_curve_pct(&a.curve, 20) < ambient_brightness_for_lux(20));
    CHECK(adapt_curve_pct(&a.curve, 0) == ambient_brightness_for_lux(0));
    CHECK(adapt_curve_pct(&a.curve, 1000) == ambient_brightness_for_lux(1000));
    CHECK(adapt_curve_pct(&a.curve, 5000) == 100);
    int prev = 0;
    for (float lux = 0; lux < 20000; lux = lux * 1.2f + 0.5f) {
        const int pct = adapt_curve_pct(&a.curve, lux);
        CHECK(pct >= prev);
        prev = pct;
    }
    // Leaving the band: the learned curve takes over (no jump back to 20 % at 50 lx later).
    CHECK(adapt_run(&a, 300, 3000) == adapt_curve_pct(&a.curve, 300));
    CHECK(adapt_run(&a, 50, 11000) == adapt_curve_pct(&a.curve, 50));
    CHECK(abs(a.target - 10) <= 1);

    // A second adjustment elsewhere keeps the first one.
    adapt_user_set(&a, 1000, 90);
    CHECK(abs(adapt_curve_pct(&a.curve, 1000) - 90) <= 1);
    CHECK(abs(adapt_curve_pct(&a.curve, 50) - 10) <= 2);

    // Brighter at night than the curve has for daylight: the brighter side is lifted too.
    adapt_init(&a, NULL);
    adapt_user_set(&a, 5, 90);
    CHECK(adapt_curve_pct(&a.curve, 100) >= 90);
    CHECK(adapt_curve_pct(&a.curve, 3000) == 100);

    // 0 % (backlight off) can be learned for the dark.
    adapt_init(&a, NULL);
    adapt_user_set(&a, 0, 0);
    CHECK(adapt_curve_pct(&a.curve, 0) == 0);
    CHECK(adapt_curve_pct(&a.curve, 200) == 40);

    // Adjusting without a reading: the value is taken, nothing learned.
    adapt_init(&a, NULL);
    adapt_user_set(&a, -1, 30);
    CHECK(!adapt_curve_learned(&a.curve));
    CHECK(adapt_update(&a, 200, 1000) == 40);

    // Reset: back to the built-in curve right away.
    adapt_user_set(&a, 200, 80);
    CHECK(adapt_run(&a, 200, 5000) == 80);
    adapt_reset(&a);
    CHECK(!adapt_curve_learned(&a.curve));
    CHECK(adapt_update(&a, 200, 1000) == 40);

    // Restoring a saved curve.
    adapt_user_set(&a, 50, 10);
    adapt_t b;
    adapt_init(&b, &a.curve);
    CHECK(abs(adapt_update(&b, 50, 1000) - 10) <= 1);
}

static void test_mdi(void)
{
    // Icon names as typed in Home Assistant, with and without the "mdi:" prefix.
    CHECK(mdi_codepoint("mdi:lightbulb") == 0xF0335);
    CHECK(mdi_codepoint("lightbulb") == 0xF0335);
    CHECK(mdi_codepoint("mdi:ab-testing") == 0xF01C9);  // first entry
    CHECK(mdi_codepoint("mdi:zodiac-virgo") != 0);       // last entry
    CHECK(mdi_codepoint("mdi:help-circle-outline") != 0);  // shown for unknown names
    CHECK(mdi_codepoint("mdi:no-such-icon") == 0);
    CHECK(mdi_codepoint("") == 0);
    CHECK(mdi_codepoint(NULL) == 0);
}

typedef struct {
    int u1h, u1r, u2h, u2r, oh, or_, other, realtime;
    int64_t first;
    char first_dest[48];
} efa_collect_t;

static void efa_collect(void *ctx, const char *line, char dir, const char *dest, int64_t when, bool realtime)
{
    efa_collect_t *c = ctx;
    if (c->first == 0) {
        c->first = when;
        snprintf(c->first_dest, sizeof(c->first_dest), "%s", dest);
    }
    c->realtime += realtime;
    if (strcmp(line, "U1") == 0) {
        dir == 'H' ? c->u1h++ : c->u1r++;
    } else if (strcmp(line, "U2") == 0) {
        dir == 'H' ? c->u2h++ : c->u2r++;
    } else if (strcmp(line, "O") == 0) {
        dir == 'H' ? c->oh++ : c->or_++;
    } else {
        c->other++;
    }
    CHECK(strncmp(dest, "Wien ", 5) != 0);  // prefix stripped
}

static void test_wl_efa(const char *fixtures)
{
    size_t len;
    char *json = read_file(fixtures, "wl_efa_praterstern.json", &len);
    efa_collect_t c;
    memset(&c, 0, sizeof(c));
    const int n = wl_parse_efa_dm(json, len, efa_collect, &c);
    printf("  WL timetable: %d departures (U1 %d/%d, U2 %d/%d, O %d/%d H/R, %d other), first to %s\n", n, c.u1h,
           c.u1r, c.u2h, c.u2r, c.oh, c.or_, c.other, c.first_dest);
    CHECK(n == 100);
    CHECK(c.u2h == 19 && c.u2r == 18 && c.u1h == 18 && c.u1r == 18 && c.oh == 9 && c.or_ == 9);
    CHECK(c.other == 9);  // tram 5
    CHECK_EQ_I64(c.first, vt_utc_from_civil(2026, 11, 29, 16, 0, 0));  // 17:00 CET
    free(json);

    // Single departure as an object, error response.
    const char *one = "{\"dm\":{},\"departureList\":{\"dateTime\":{\"year\":\"2026\",\"month\":\"7\","
                      "\"day\":\"1\",\"hour\":\"8\",\"minute\":\"5\"},\"realDateTime\":{\"year\":\"2026\","
                      "\"month\":\"7\",\"day\":\"1\",\"hour\":\"8\",\"minute\":\"7\"},\"servingLine\":{"
                      "\"number\":\"O\",\"direction\":\"Wien Raxstra\u00dfe\",\"liErgRiProj\":{\"direction\":\"R\"}}}}";
    memset(&c, 0, sizeof(c));
    CHECK(wl_parse_efa_dm(one, strlen(one), efa_collect, &c) == 1);
    CHECK(c.or_ == 1 && c.realtime == 1);
    CHECK_EQ_I64(c.first, vt_utc_from_civil(2026, 7, 1, 6, 7, 0));  // 08:07 CEST, realDateTime wins
    CHECK(wl_parse_efa_dm("{\"x\":1}", 7, efa_collect, &c) == -1);
}

static void test_ota_version(void)
{
    int v[3];
    CHECK(ota_parse_release("v1.2.3", v) && v[0] == 1 && v[1] == 2 && v[2] == 3);
    CHECK(ota_parse_release("0.10.0", v) && v[1] == 10);
    CHECK(!ota_parse_release("v1.2.3-4-gabc1234-dirty", v));
    CHECK(!ota_parse_release("b86e4d6-dirty", v));
    CHECK(!ota_parse_release("v1.2", v));
    CHECK(ota_parse_prefix("v1.2.3-4-gabc1234-dirty", v) && v[2] == 3);

    // Release builds: newer only (numeric, not string order).
    CHECK(ota_should_update("v0.9.0", "v0.10.0", false));
    CHECK(!ota_should_update("v0.10.0", "v0.9.0", false));
    CHECK(!ota_should_update("v1.0.0", "v1.0.0", true));
    CHECK(!ota_should_update("v1.0.0", "latest", false));
    // Development builds: never automatically; by hand unless older than the base tag.
    CHECK(!ota_should_update("v1.0.0-2-gabc1234", "v1.1.0", false));
    CHECK(ota_should_update("v1.0.0-2-gabc1234", "v1.1.0", true));
    CHECK(ota_should_update("v1.0.0-2-gabc1234", "v1.0.0", true));
    CHECK(!ota_should_update("v1.0.0-2-gabc1234", "v0.9.0", true));
    CHECK(ota_should_update("b86e4d6-dirty", "v0.1.0", true));
}

static void test_http_date(void)
{
    int64_t t = 0;
    CHECK(http_date_parse("Sun, 29 Nov 2026 18:37:00 GMT", &t));
    CHECK_EQ_I64(t, 1795977420);
    CHECK(http_date_parse("Tue, 29 Feb 2028 00:00:00 GMT", &t));  // leap day
    CHECK_EQ_I64(t, 1835395200);
    CHECK(http_date_parse("Fri, 01 Jan 2027 00:00:59 GMT", &t));
    CHECK_EQ_I64(t, 1798761659);
    CHECK(!http_date_parse("Sun, 29 Nov 2026 18:37:00", &t));      // no GMT
    CHECK(!http_date_parse("Sun, 29 Foo 2026 18:37:00 GMT", &t));  // month
    CHECK(!http_date_parse("Thu, 01 Jan 1970 00:00:00 GMT", &t));  // too old to be real
    CHECK(!http_date_parse("", &t));
    CHECK(!http_date_parse(NULL, &t));
}

static void test_ha_button(void)
{
    CHECK(ha_button_state_parse("ON") == HA_BUTTON_STATE_ON);
    CHECK(ha_button_state_parse("on") == HA_BUTTON_STATE_ON);
    CHECK(ha_button_state_parse("1") == HA_BUTTON_STATE_ON);
    CHECK(ha_button_state_parse("OFF") == HA_BUTTON_STATE_OFF);
    CHECK(ha_button_state_parse("false") == HA_BUTTON_STATE_OFF);
    // Cleared, or the mirrored entity has no on/off state: back to a plain button.
    CHECK(ha_button_state_parse("") == HA_BUTTON_STATE_NONE);
    CHECK(ha_button_state_parse("None") == HA_BUTTON_STATE_NONE);
    CHECK(ha_button_state_parse("unavailable") == HA_BUTTON_STATE_NONE);

    // What is reported back parses to the same state.
    for (int s = HA_BUTTON_STATE_NONE; s <= HA_BUTTON_STATE_ON; s++) {
        CHECK((int)ha_button_state_parse(ha_button_state_payload((ha_button_state_t)s)) == s);
    }

    // The second icon only while off, and only if there is one.
    CHECK(ha_button_icon(HA_BUTTON_STATE_NONE, 0xF0335, 0xF0E4F) == 0xF0335);
    CHECK(ha_button_icon(HA_BUTTON_STATE_ON, 0xF0335, 0xF0E4F) == 0xF0335);
    CHECK(ha_button_icon(HA_BUTTON_STATE_OFF, 0xF0335, 0xF0E4F) == 0xF0E4F);
    CHECK(ha_button_icon(HA_BUTTON_STATE_OFF, 0xF0335, 0) == 0xF0335);
}

static void test_fermax_relay(void)
{
    // Normally closed (default): energised = muted, off = rings (fail-safe).
    CHECK(fermax_mute_level(false, true) == 1);
    CHECK(fermax_mute_level(false, false) == 0);
    // Normally open: inverted, off = silent.
    CHECK(fermax_mute_level(true, true) == 0);
    CHECK(fermax_mute_level(true, false) == 1);
}

static void test_dir_reset(void)
{
    // Range and step; the default is a valid setting.
    CHECK(dir_reset_clamp(DIR_RESET_DEFAULT) == 30);
    CHECK(dir_reset_clamp(0) == 5);
    CHECK(dir_reset_clamp(5) == 5);
    CHECK(dir_reset_clamp(32) == 30);
    CHECK(dir_reset_clamp(33) == 35);
    CHECK(dir_reset_clamp(120) == 120);
    CHECK(dir_reset_clamp(255) == 120);

    CHECK(!dir_reset_due(30 * 60 - 1, 30));
    CHECK(dir_reset_due(30 * 60, 30));
    CHECK(!dir_reset_due(5 * 60 - 1, 5));
    CHECK(dir_reset_due(5 * 60, 5));
    CHECK(!dir_reset_due((int64_t)365 * 86400, DIR_RESET_NEVER));

    // Timed: a tap always holds the other direction.
    CHECK(dir_reset_tap(0, 0, 30) == 1);
    CHECK(dir_reset_tap(1, 0, 30) == 0);
    CHECK(dir_reset_tap(1, 1, 30) == 0);
    // Never: the opposite direction is held, tapping back follows the default again.
    CHECK(dir_reset_tap(0, 0, DIR_RESET_NEVER) == 1);
    CHECK(dir_reset_tap(1, 0, DIR_RESET_NEVER) == -1);
    CHECK(dir_reset_tap(1, 1, DIR_RESET_NEVER) == 0);  // default is 1 (0 has no departures)
    CHECK(dir_reset_tap(0, 1, DIR_RESET_NEVER) == -1);

    char text[64];
    dir_reset_help(text, sizeof(text), 30);
    CHECK(strcmp(text, "Gegenrichtung (für 30 Minuten)") == 0);
    dir_reset_help(text, sizeof(text), 120);
    CHECK(strcmp(text, "Gegenrichtung (für 120 Minuten)") == 0);
    dir_reset_help(text, sizeof(text), DIR_RESET_NEVER);
    CHECK(strcmp(text, "Gegenrichtung (bis zum nächsten Antippen)") == 0);
}

int main(int argc, char **argv)
{
    const char *fixtures = argc > 1 ? argv[1] : "test/fixtures";
    test_time();
    test_board();
    test_board_merge();
    test_ota_version();
    test_http_date();
    test_ha_button();
    test_fermax_relay();
    test_dir_reset();
    test_wl(fixtures);
    test_wl_traffic_info(fixtures);
    test_oebb(fixtures);
    test_oebb_mgate(fixtures);
    test_wl_efa(fixtures);
    test_ambient();
    test_adapt();
    test_mdi();
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
