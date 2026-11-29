// Host-side tests for the transit parsers and board model.
// Build + run: test/run_tests.sh
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "transit_parse.h"
#include "vienna_time.h"
#include "ambient_calc.h"
#include "mdi_icons.h"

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

static void test_wl(const char *fixtures)
{
    size_t len;
    char *json = read_file(fixtures, "wl_praterstern.json", &len);
    collect_t c;
    memset(&c, 0, sizeof(c));
    const int n = wl_parse_monitor(json, len, wl_collect, &c);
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

    CHECK(wl_parse_monitor("{\"data\":{}}", 11, wl_collect, &c) == -1);
    CHECK(wl_parse_monitor("not json", 8, wl_collect, &c) == -1);
    free(json);
}

// --- ÖBB --------------------------------------------------------------------

typedef struct {
    int s_bahn;
    int other;
    int realtime;
    int64_t first;
    char first_dest[96];
    bool dest_ascii_ok;
} oebb_collect_t;

static void oebb_collect(void *ctx, const char *product, const char *dest, int64_t when, bool realtime,
                         int vehicle)
{
    CHECK(vehicle == OEBB_VEHICLE_UNKNOWN);  // stboard has no remarks
    oebb_collect_t *c = ctx;
    if (strncmp(product, "S ", 2) == 0) {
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
    CHECK(n == 2);                 // cancelled train skipped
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
    int64_t first;
    char first_line[16];
    char first_dest[96];
} mgate_collect_t;

static void mgate_collect(void *ctx, const char *product, const char *dest, int64_t when, bool realtime,
                          int vehicle)
{
    mgate_collect_t *c = ctx;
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
    CHECK(strcmp(c.first_line, "S 1") == 0);
    CHECK(strcmp(c.first_dest, "Wien Floridsdorf") == 0);
    CHECK_EQ_I64(c.first, vt_utc_from_civil(2026, 11, 29, 9, 44, 0));  // 10:44 CET
    free(json);

    json = read_file(fixtures, "oebb_mgate_south.json", &len);
    memset(&c, 0, sizeof(c));
    n = oebb_parse_mgate(json, len, mgate_collect, &c);
    printf("  OEBB mgate south: %d departures (%d S-Bahn) - Stammstrecke closed\n", n, c.sbahn);
    CHECK(n > 0);
    CHECK(c.sbahn == 0 && c.rex == 0);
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
        "\"stbStop\":{\"dTimeS\":\"235900\",\"dCncl\":true}}"
        "]}}]}";
    memset(&c, 0, sizeof(c));
    n = oebb_parse_mgate(synthetic, strlen(synthetic), mgate_collect, &c);
    CHECK(n == 2);                       // cancelled train skipped
    CHECK(c.realtime == 1);              // dTimeR present = live, even when on time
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

int main(int argc, char **argv)
{
    const char *fixtures = argc > 1 ? argv[1] : "test/fixtures";
    test_time();
    test_board();
    test_wl(fixtures);
    test_oebb(fixtures);
    test_oebb_mgate(fixtures);
    test_ambient();
    test_mdi();
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
