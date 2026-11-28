#include <stdio.h>
#include <string.h>
#include <time.h>
#include <assert.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "lwip/ip4_addr.h"
#include "net.h"
#include "transit.h"
#include "ui.h"
#include "ui_internal.h"

// Montserrat Medium (SIL OFL 1.1, see fonts/OFL.txt), rendered at runtime with
// LVGL's TinyTTF so German characters (ä ö ü ß) work at any size.
extern const uint8_t font_ttf_start[] asm("_binary_Montserrat_Medium_ttf_start");
extern const uint8_t font_ttf_end[] asm("_binary_Montserrat_Medium_ttf_end");

extern const lv_image_dsc_t img_sbahn_80;  // img_sbahn_80.c, generated from assets/S-Bahn_Austria.svg

#define MAX_ROWS        8
#define MANUAL_DIR_S    (30 * 60)  // a direction chosen by tapping is kept this long
#define STALE_AFTER_S   300     // data older than this is greyed out

typedef struct {
    lv_obj_t *row;
    lv_obj_t *label;
    lv_obj_t *min_box[BOARD_SHOW_DEPS];
    lv_obj_t *min_lbl[BOARD_SHOW_DEPS];
    lv_obj_t *rt_icon[BOARD_SHOW_DEPS];
    lv_obj_t *empty;
    int       base;         // default direction right now: 0, or 1 while direction 0 has no departures
    int       manual_dir;   // direction chosen by tapping, -1 = none (follow base)
    int64_t   manual_at;    // monotonic seconds of the tap; manual choice expires after MANUAL_DIR_S
    int       dir;          // direction currently shown
} row_ui_t;

ui_fonts_t g_ui_font;
static row_ui_t s_rows[MAX_ROWS];
static size_t s_row_count;
static lv_obj_t *s_time;
static lv_obj_t *s_date;
static lv_obj_t *s_status;
static board_row_data_t *s_snapshot;  // PSRAM copy of the board data, refreshed every second

// Long-press overview (next departures of one row/direction).
#define OVERVIEW_CLOSE_S 30
static lv_obj_t *s_ov;
static size_t s_ov_row;
static int s_ov_dir;
static int64_t s_ov_opened;
static lv_obj_t *s_ov_item[BOARD_DETAIL_DEPS];
static lv_obj_t *s_ov_line[BOARD_DETAIL_DEPS];
static lv_obj_t *s_ov_dest[BOARD_DETAIL_DEPS];
static lv_obj_t *s_ov_min[BOARD_DETAIL_DEPS];
static lv_obj_t *s_ov_rt[BOARD_DETAIL_DEPS];
static lv_obj_t *s_ov_empty;

static const char *const WEEKDAY[] = { "Sonntag", "Montag", "Dienstag", "Mittwoch",
                                       "Donnerstag", "Freitag", "Samstag" };
static const char *const MONTH[] = { "Jänner", "Februar", "März", "April", "Mai", "Juni", "Juli",
                                     "August", "September", "Oktober", "November", "Dezember" };

static lv_font_t *ttf(int px)
{
    lv_font_t *f = lv_tiny_ttf_create_data(font_ttf_start, (size_t)(font_ttf_end - font_ttf_start), px);
    return f ? f : (lv_font_t *)&lv_font_montserrat_24;
}

static int64_t mono_s(void)
{
    return esp_timer_get_time() / 1000000;  // 64-bit, does not wrap like lv_tick_get()
}

// --------------------------------------------------------------------------
// Departure rows
// --------------------------------------------------------------------------

// Show the manually chosen direction if any, else the automatic default.
static void row_apply_dir(size_t i, bool force)
{
    row_ui_t *r = &s_rows[i];
    const int dir = r->manual_dir >= 0 ? r->manual_dir : r->base;
    if (dir != r->dir || force) {
        r->dir = dir;
        lv_label_set_text(r->label, g_board_rows[i].dir[dir].label);
    }
}

static void on_row_clicked(lv_event_t *e)
{
    const size_t i = (size_t)(uintptr_t)lv_event_get_user_data(e);
    row_ui_t *r = &s_rows[i];
    // Store the chosen direction itself (not "flipped"), so it stays put even if the
    // automatic default changes meanwhile. Tapping again switches back.
    r->manual_dir = 1 - r->dir;
    r->manual_at = mono_s();
    row_apply_dir(i, false);
}

static void make_unclickable(lv_obj_t *o)
{
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

/**
 * Line badge, 96x80: a rounded rectangle in the line colour with the line name,
 * or a logo image when the row configures one (S-Bahn).
 */
static lv_obj_t *create_badge(lv_obj_t *parent, const board_row_cfg_t *cfg)
{
    lv_obj_t *badge = lv_obj_create(parent);
    make_unclickable(badge);
    lv_obj_set_size(badge, 96, 80);
    lv_obj_set_style_border_width(badge, 0, 0);
    lv_obj_set_style_pad_all(badge, 0, 0);

    if (cfg->badge_icon && strcmp(cfg->badge_icon, "sbahn") == 0) {
        lv_obj_set_style_bg_opa(badge, LV_OPA_TRANSP, 0);
        lv_obj_t *img = lv_image_create(badge);
        lv_image_set_src(img, &img_sbahn_80);
        lv_obj_center(img);
        return badge;
    }

    lv_obj_set_style_radius(badge, 16, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(cfg->badge_bg), 0);
    lv_obj_t *lbl = lv_label_create(badge);
    lv_obj_set_style_text_font(lbl, g_ui_font.badge, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(cfg->badge_fg), 0);
    lv_label_set_text(lbl, cfg->badge);
    lv_obj_center(lbl);
    return badge;
}

// --------------------------------------------------------------------------
// Long-press overview: next BOARD_DETAIL_DEPS departures with line + destination
// --------------------------------------------------------------------------

static void overview_close(void)
{
    if (s_ov) {
        lv_obj_delete_async(s_ov);  // may run inside the overlay's own click event
        s_ov = NULL;
    }
}

static void on_overview_clicked(lv_event_t *e)
{
    overview_close();
}

static void overview_update(int64_t now, bool have_time)
{
    if (s_ov == NULL) {
        return;
    }
    if (mono_s() - s_ov_opened >= OVERVIEW_CLOSE_S) {
        overview_close();
        return;
    }
    const board_row_cfg_t *cfg = &g_board_rows[s_ov_row];
    const board_dep_t *deps[BOARD_DETAIL_DEPS];
    // The overview lists everything still to come (min 0); the ones that can't be
    // reached on foot any more are shown with grey minutes.
    const int n = have_time ? board_next_deps(&s_snapshot[s_ov_row].dir[s_ov_dir], now, 0,
                                              deps, BOARD_DETAIL_DEPS)
                            : 0;
    for (int k = 0; k < BOARD_DETAIL_DEPS; k++) {
        if (k >= n) {
            lv_obj_add_flag(s_ov_item[k], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(s_ov_item[k], LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_ov_line[k], deps[k]->line[0] ? deps[k]->line : cfg->badge);
        lv_label_set_text(s_ov_dest[k], deps[k]->dest);
        const int mins = (int)((deps[k]->when - now) / 60);
        lv_label_set_text_fmt(s_ov_min[k], "%d", mins);
        lv_obj_set_style_text_color(s_ov_min[k],
                                    lv_color_hex(mins < g_board_min_minutes ? COLOR_MUTED : COLOR_TEXT), 0);
        if (deps[k]->realtime) {
            lv_obj_remove_flag(s_ov_rt[k], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_ov_rt[k], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (n == 0) {
        lv_obj_remove_flag(s_ov_empty, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ov_empty, LV_OBJ_FLAG_HIDDEN);
    }
}

static lv_obj_t *plain_container(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    make_unclickable(o);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    return o;
}

static void overview_open(size_t i)
{
    overview_close();
    const board_row_cfg_t *cfg = &g_board_rows[i];
    s_ov_row = i;
    s_ov_dir = s_rows[i].dir;
    s_ov_opened = mono_s();

    // Dimmed full-screen overlay on the top layer; a tap anywhere closes it.
    s_ov = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_ov, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_ov, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_ov, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_ov, 0, 0);
    lv_obj_set_style_radius(s_ov, 0, 0);
    lv_obj_set_style_pad_all(s_ov, 0, 0);
    // Note: the default theme gives every container its own (dark) text colour, so
    // inheritance from here stops at the panel - each label sets its colour itself.
    lv_obj_set_style_text_color(s_ov, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_add_event_cb(s_ov, on_overview_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *panel = lv_obj_create(s_ov);
    make_unclickable(panel);  // taps fall through to the overlay -> close
    lv_obj_set_size(panel, 720 - 48, LV_SIZE_CONTENT);
    lv_obj_align(panel, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(COLOR_ROW), 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 18, 0);
    lv_obj_set_style_pad_all(panel, 24, 0);
    lv_obj_set_style_pad_row(panel, 14, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);

    // Header: line badge + direction.
    lv_obj_t *head = plain_container(panel);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(head, 20, 0);
    create_badge(head, cfg);
    lv_obj_t *title = lv_label_create(head);
    lv_obj_set_flex_grow(title, 1);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(title, g_ui_font.title, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_TEXT), 0);
    lv_label_set_text_fmt(title, "Richtung %s", cfg->dir[s_ov_dir].label);

    // Departure lines: [S3]  Hollabrunn ........ (rt) 12
    for (int k = 0; k < BOARD_DETAIL_DEPS; k++) {
        lv_obj_t *item = plain_container(panel);
        lv_obj_set_size(item, lv_pct(100), 72);
        lv_obj_set_flex_flow(item, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(item, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(item, 16, 0);
        s_ov_item[k] = item;

        lv_obj_t *lb = lv_obj_create(item);
        make_unclickable(lb);
        lv_obj_set_size(lb, 96, 56);
        lv_obj_set_style_radius(lb, 12, 0);
        lv_obj_set_style_border_width(lb, 0, 0);
        lv_obj_set_style_pad_all(lb, 0, 0);
        lv_obj_set_style_bg_color(lb, lv_color_hex(cfg->badge_bg), 0);
        s_ov_line[k] = lv_label_create(lb);
        lv_obj_set_style_text_font(s_ov_line[k], g_ui_font.body, 0);
        lv_obj_set_style_text_color(s_ov_line[k], lv_color_hex(cfg->badge_fg), 0);
        lv_obj_center(s_ov_line[k]);

        s_ov_dest[k] = lv_label_create(item);
        lv_obj_set_flex_grow(s_ov_dest[k], 1);
        lv_label_set_long_mode(s_ov_dest[k], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(s_ov_dest[k], g_ui_font.body, 0);
        lv_obj_set_style_text_color(s_ov_dest[k], lv_color_hex(COLOR_TEXT), 0);

        s_ov_rt[k] = lv_label_create(item);
        lv_obj_set_style_text_font(s_ov_rt[k], &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(s_ov_rt[k], lv_color_hex(COLOR_REALTIME), 0);
        lv_label_set_text(s_ov_rt[k], LV_SYMBOL_WIFI);

        s_ov_min[k] = lv_label_create(item);
        lv_obj_set_width(s_ov_min[k], 72);
        lv_obj_set_style_text_align(s_ov_min[k], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_text_font(s_ov_min[k], g_ui_font.label, 0);
        lv_obj_set_style_text_color(s_ov_min[k], lv_color_hex(COLOR_TEXT), 0);
    }

    s_ov_empty = lv_label_create(panel);
    lv_obj_set_style_text_font(s_ov_empty, g_ui_font.body, 0);
    lv_obj_set_style_text_color(s_ov_empty, lv_color_hex(COLOR_MUTED), 0);
    lv_label_set_text(s_ov_empty, "Keine Abfahrten in dieser Richtung");

    lv_obj_t *hint = lv_label_create(panel);
    lv_obj_set_style_text_font(hint, g_ui_font.small, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(COLOR_MUTED), 0);
    lv_label_set_text(hint, "Antippen zum Schließen");

    overview_update((int64_t)time(NULL), net_time_synced());
}

static void on_row_long_pressed(lv_event_t *e)
{
    overview_open((size_t)(uintptr_t)lv_event_get_user_data(e));
}

static void build_row(lv_obj_t *parent, size_t i)
{
    const board_row_cfg_t *cfg = &g_board_rows[i];
    row_ui_t *r = &s_rows[i];

    r->row = lv_obj_create(parent);
    lv_obj_set_size(r->row, lv_pct(100), 120);
    lv_obj_remove_flag(r->row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(r->row, lv_color_hex(COLOR_ROW), 0);
    lv_obj_set_style_bg_color(r->row, lv_color_hex(COLOR_ROW_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(r->row, 0, 0);
    lv_obj_set_style_radius(r->row, 18, 0);
    lv_obj_set_style_pad_hor(r->row, 16, 0);
    lv_obj_set_style_pad_ver(r->row, 0, 0);
    lv_obj_set_style_pad_column(r->row, 12, 0);
    lv_obj_set_flex_flow(r->row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r->row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    // Tap = opposite direction; hold = overview of the next departures.
    // SHORT_CLICKED (not CLICKED) so releasing after a long press doesn't also flip.
    lv_obj_add_event_cb(r->row, on_row_clicked, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)i);
    lv_obj_add_event_cb(r->row, on_row_long_pressed, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)i);

    // Line badge in the line colour (or the S-Bahn logo).
    create_badge(r->row, cfg);

    // Direction.
    r->label = lv_label_create(r->row);
    lv_obj_set_flex_grow(r->label, 1);
    lv_obj_set_style_text_font(r->label, g_ui_font.label, 0);
    lv_label_set_long_mode(r->label, LV_LABEL_LONG_MODE_DOTS);

    // Next departures: number with a real-time icon above it.
    for (int k = 0; k < BOARD_SHOW_DEPS; k++) {
        lv_obj_t *box = lv_obj_create(r->row);
        make_unclickable(box);
        lv_obj_set_size(box, 76, 96);  // numbers are right-aligned: wider box = more space between times
        lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(box, 0, 0);
        lv_obj_set_style_pad_all(box, 0, 0);
        r->min_box[k] = box;

        r->rt_icon[k] = lv_label_create(box);
        lv_obj_set_style_text_font(r->rt_icon[k], &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(r->rt_icon[k], lv_color_hex(COLOR_REALTIME), 0);
        lv_label_set_text(r->rt_icon[k], LV_SYMBOL_WIFI);
        lv_obj_align(r->rt_icon[k], LV_ALIGN_TOP_LEFT, 0, 8);

        r->min_lbl[k] = lv_label_create(box);
        lv_obj_set_style_text_font(r->min_lbl[k], g_ui_font.minutes, 0);
        lv_obj_align(r->min_lbl[k], LV_ALIGN_BOTTOM_RIGHT, 0, -14);
    }

    r->empty = lv_label_create(r->row);
    lv_obj_set_style_text_font(r->empty, g_ui_font.small, 0);
    lv_obj_set_style_text_color(r->empty, lv_color_hex(COLOR_MUTED), 0);
    lv_label_set_text(r->empty, "keine Abfahrten");

    lv_obj_set_style_text_color(r->label, lv_color_hex(COLOR_TEXT), 0);
    r->base = 0;
    r->manual_dir = -1;
    row_apply_dir(i, true);
}

static void update_row(size_t i, const board_row_data_t *data, int64_t now, bool have_time, bool stale)
{
    row_ui_t *r = &s_rows[i];
    int mins[BOARD_SHOW_DEPS];
    bool rt[BOARD_SHOW_DEPS];

    // Default direction: the configured one (0), unless it has nothing reachable while the
    // opposite does (e.g. S-Bahn to Rennweg during the Stammstrecke closure). Re-evaluated
    // every second, so it switches back as soon as direction 0 has departures again.
    if (have_time) {
        const bool has0 = board_next(&data->dir[0], now, g_board_min_minutes, mins, rt, 1) > 0;
        const bool has1 = board_next(&data->dir[1], now, g_board_min_minutes, mins, rt, 1) > 0;
        r->base = (!has0 && has1) ? 1 : 0;
    }
    if (r->manual_dir >= 0 && mono_s() - r->manual_at >= MANUAL_DIR_S) {
        r->manual_dir = -1;  // back to the automatic default after 30 minutes
    }
    row_apply_dir(i, false);

    const int n = have_time ? board_next(&data->dir[r->dir], now, g_board_min_minutes,
                                         mins, rt, BOARD_SHOW_DEPS)
                            : 0;

    for (int k = 0; k < BOARD_SHOW_DEPS; k++) {
        if (k < n) {
            lv_obj_remove_flag(r->min_box[k], LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text_fmt(r->min_lbl[k], "%d", mins[k]);
            lv_obj_set_style_text_color(r->min_lbl[k],
                                        lv_color_hex(stale ? COLOR_MUTED : COLOR_TEXT), 0);
            if (rt[k] && !stale) {
                lv_obj_remove_flag(r->rt_icon[k], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(r->rt_icon[k], LV_OBJ_FLAG_HIDDEN);
            }
        } else {
            lv_obj_add_flag(r->min_box[k], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (n > 0) {
        lv_obj_add_flag(r->empty, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(r->empty, LV_OBJ_FLAG_HIDDEN);
    }
}

// --------------------------------------------------------------------------
// Periodic refresh
// --------------------------------------------------------------------------

static void update_status(const transit_status_t *st, int64_t now, bool have_time)
{
    char buf[160];
    const net_status_t ns = net_get_status();
    switch (ns.state) {
    case NET_STATE_UNCONFIGURED:
        snprintf(buf, sizeof(buf), "Kein WLAN eingerichtet: Zahnrad oben rechts antippen");
        break;
    case NET_STATE_CONNECTING:
        snprintf(buf, sizeof(buf), net_reason_is_auth_failure(ns.last_reason) && ns.failed_attempts > 0
                                       ? "WLAN-Verbindung fehlgeschlagen: Passwort in den Einstellungen prüfen"
                                       : "WLAN verbindet …");
        break;
    case NET_STATE_CONNECTED:
    default: {
        if (!have_time) {
            snprintf(buf, sizeof(buf), "Warte auf Uhrzeit …");
        } else if (st->wl_updated == 0 && st->oebb_updated == 0) {
            snprintf(buf, sizeof(buf), "Lade Abfahrten …");
        } else {
            // Only say something when data is missing or old; normally the line stays hidden.
            const bool wl_bad = st->wl_updated == 0 || now - st->wl_updated > 120;
            const bool ob_bad = st->oebb_updated == 0 || now - st->oebb_updated > 240;
            if (!wl_bad && !ob_bad) {
                lv_obj_add_flag(s_status, LV_OBJ_FLAG_HIDDEN);
                return;
            }
            snprintf(buf, sizeof(buf), "Keine aktuellen Daten von %s",
                     wl_bad && ob_bad ? "Wiener Linien und ÖBB" : (wl_bad ? "Wiener Linien" : "ÖBB"));
        }
        break;
    }
    }
    lv_label_set_text(s_status, buf);
    lv_obj_remove_flag(s_status, LV_OBJ_FLAG_HIDDEN);
}

static void refresh_cb(lv_timer_t *t)
{
    // Runs inside the LVGL task: no extra display lock needed.
    const bool have_time = net_time_synced();
    const int64_t now = (int64_t)time(NULL);

    if (have_time) {
        struct tm tm;
        const time_t tt = (time_t)now;
        localtime_r(&tt, &tm);
        lv_label_set_text_fmt(s_time, "%02d:%02d", tm.tm_hour, tm.tm_min);
        lv_label_set_text_fmt(s_date, "%s, %d. %s %d", WEEKDAY[tm.tm_wday], tm.tm_mday,
                              MONTH[tm.tm_mon], tm.tm_year + 1900);
    } else {
        lv_label_set_text(s_time, "--:--");
        lv_label_set_text(s_date, "");
    }

    transit_status_t st;
    transit_snapshot(s_snapshot, MAX_ROWS, &st);

    for (size_t i = 0; i < s_row_count; i++) {
        const bool wl = g_board_rows[i].src == TRANSIT_SRC_WL;
        const int64_t updated = wl ? st.wl_updated : st.oebb_updated;
        const bool stale = updated == 0 || now - updated > STALE_AFTER_S;
        update_row(i, &s_snapshot[i], now, have_time && updated != 0, stale);
    }
    overview_update(now, have_time);
    update_status(&st, now, have_time);
}

// --------------------------------------------------------------------------

static void on_settings_clicked(lv_event_t *e)
{
    ui_settings_open();
}

void ui_init(void)
{
    bsp_display_lock(-1);

    g_ui_font.clock = ttf(150);
    g_ui_font.date = ttf(34);
    g_ui_font.badge = ttf(44);
    g_ui_font.label = ttf(34);
    g_ui_font.minutes = ttf(48);
    g_ui_font.small = ttf(24);
    g_ui_font.title = ttf(40);
    g_ui_font.body = ttf(30);

    s_snapshot = heap_caps_calloc(MAX_ROWS, sizeof(*s_snapshot), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    assert(s_snapshot != NULL);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(COLOR_TEXT), 0);

    s_time = lv_label_create(scr);
    lv_obj_set_style_text_font(s_time, g_ui_font.clock, 0);
    lv_obj_align(s_time, LV_ALIGN_TOP_MID, 0, 30);

    s_date = lv_label_create(scr);
    lv_obj_set_style_text_font(s_date, g_ui_font.date, 0);
    lv_obj_set_style_text_color(s_date, lv_color_hex(COLOR_MUTED), 0);
    lv_obj_align(s_date, LV_ALIGN_TOP_MID, 0, 210);

    lv_obj_t *title = lv_label_create(scr);
    lv_obj_set_style_text_font(title, g_ui_font.small, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COLOR_MUTED), 0);
    lv_label_set_text(title, "PRATERSTERN");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 32, 290);

    lv_obj_t *list = lv_obj_create(scr);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(list, 720 - 2 * 16, LV_SIZE_CONTENT);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 330);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 14, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);

    s_row_count = g_board_row_count < MAX_ROWS ? g_board_row_count : MAX_ROWS;
    for (size_t i = 0; i < s_row_count; i++) {
        build_row(list, i);
    }

    s_status = lv_label_create(scr);
    lv_obj_set_width(s_status, 720 - 64);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_status, g_ui_font.small, 0);
    lv_obj_set_style_text_color(s_status, lv_color_hex(COLOR_MUTED), 0);
    lv_obj_align(s_status, LV_ALIGN_BOTTOM_LEFT, 32, -28);

    // Settings (gear) button, top right.
    lv_obj_t *gear = lv_button_create(scr);
    lv_obj_set_size(gear, 104, 104);
    lv_obj_align(gear, LV_ALIGN_TOP_RIGHT, -12, 20);
    lv_obj_set_style_bg_opa(gear, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(gear, lv_color_hex(COLOR_ROW_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(gear, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(gear, 0, 0);
    lv_obj_set_style_radius(gear, 52, 0);
    lv_obj_add_event_cb(gear, on_settings_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *gear_icon = lv_label_create(gear);
    lv_obj_set_style_text_font(gear_icon, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(gear_icon, lv_color_hex(COLOR_MUTED), 0);
    lv_label_set_text(gear_icon, LV_SYMBOL_SETTINGS);
    lv_obj_center(gear_icon);

    refresh_cb(NULL);
    lv_timer_create(refresh_cb, 1000, NULL);

    bsp_display_unlock();
}
