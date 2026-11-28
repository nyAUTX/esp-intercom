#include <stdio.h>
#include <string.h>
#include <time.h>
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

#define MAX_ROWS        8
#define FLIP_REVERT_S   30      // flipped rows return to the default direction
#define STALE_AFTER_S   300     // data older than this is greyed out

typedef struct {
    lv_obj_t *row;
    lv_obj_t *label;
    lv_obj_t *min_box[BOARD_SHOW_DEPS];
    lv_obj_t *min_lbl[BOARD_SHOW_DEPS];
    lv_obj_t *rt_icon[BOARD_SHOW_DEPS];
    lv_obj_t *unit;
    lv_obj_t *empty;
    int       dir;          // 0 = default direction, 1 = opposite
    int64_t   flipped_at;   // monotonic seconds when flipped
} row_ui_t;

ui_fonts_t g_ui_font;
static row_ui_t s_rows[MAX_ROWS];
static size_t s_row_count;
static lv_obj_t *s_time;
static lv_obj_t *s_date;
static lv_obj_t *s_status;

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

static void row_set_dir(size_t i, int dir)
{
    row_ui_t *r = &s_rows[i];
    r->dir = dir;
    r->flipped_at = dir ? mono_s() : 0;
    lv_label_set_text(r->label, g_board_rows[i].dir[dir].label);
    lv_obj_set_style_text_color(r->label, lv_color_hex(dir ? COLOR_FLIPPED : COLOR_TEXT), 0);
}

static void on_row_clicked(lv_event_t *e)
{
    const size_t i = (size_t)(uintptr_t)lv_event_get_user_data(e);
    row_set_dir(i, s_rows[i].dir ? 0 : 1);
}

static void make_unclickable(lv_obj_t *o)
{
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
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
    lv_obj_add_event_cb(r->row, on_row_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

    // Line badge in the line colour.
    lv_obj_t *badge = lv_obj_create(r->row);
    make_unclickable(badge);
    lv_obj_set_size(badge, 96, 80);
    lv_obj_set_style_radius(badge, 16, 0);
    lv_obj_set_style_border_width(badge, 0, 0);
    lv_obj_set_style_pad_all(badge, 0, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(cfg->badge_bg), 0);
    lv_obj_t *badge_lbl = lv_label_create(badge);
    lv_obj_set_style_text_font(badge_lbl, g_ui_font.badge, 0);
    lv_obj_set_style_text_color(badge_lbl, lv_color_hex(cfg->badge_fg), 0);
    lv_label_set_text(badge_lbl, cfg->badge);
    lv_obj_center(badge_lbl);

    // Direction.
    r->label = lv_label_create(r->row);
    lv_obj_set_flex_grow(r->label, 1);
    lv_obj_set_style_text_font(r->label, g_ui_font.label, 0);
    lv_label_set_long_mode(r->label, LV_LABEL_LONG_MODE_DOTS);

    // Next departures: number with a real-time icon above it.
    for (int k = 0; k < BOARD_SHOW_DEPS; k++) {
        lv_obj_t *box = lv_obj_create(r->row);
        make_unclickable(box);
        lv_obj_set_size(box, 64, 96);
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

    r->unit = lv_label_create(r->row);
    lv_obj_set_style_text_font(r->unit, g_ui_font.small, 0);
    lv_obj_set_style_text_color(r->unit, lv_color_hex(COLOR_MUTED), 0);
    lv_label_set_text(r->unit, "min");

    row_set_dir(i, 0);
}

static void update_row(size_t i, const board_row_data_t *data, int64_t now, bool have_time, bool stale)
{
    row_ui_t *r = &s_rows[i];
    if (r->dir && mono_s() - r->flipped_at >= FLIP_REVERT_S) {
        row_set_dir(i, 0);
    }

    int mins[BOARD_SHOW_DEPS];
    bool rt[BOARD_SHOW_DEPS];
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
        lv_obj_remove_flag(r->unit, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(r->empty, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(r->unit, LV_OBJ_FLAG_HIDDEN);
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
            const int wl_age = st->wl_updated ? (int)(now - st->wl_updated) : -1;
            const int ob_age = st->oebb_updated ? (int)(now - st->oebb_updated) : -1;
            snprintf(buf, sizeof(buf), "Wiener Linien %s%s · ÖBB %s%s",
                     wl_age < 0 ? "–" : (wl_age < 90 ? "aktuell" : "veraltet"), st->wl_error ? " (Fehler)" : "",
                     ob_age < 0 ? "–" : (ob_age < 180 ? "aktuell" : "veraltet"), st->oebb_error ? " (Fehler)" : "");
        }
        break;
    }
    }
    lv_label_set_text(s_status, buf);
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

    static board_row_data_t rows[MAX_ROWS];
    transit_status_t st;
    transit_snapshot(rows, MAX_ROWS, &st);

    for (size_t i = 0; i < s_row_count; i++) {
        const bool wl = g_board_rows[i].src == TRANSIT_SRC_WL;
        const int64_t updated = wl ? st.wl_updated : st.oebb_updated;
        const bool stale = updated == 0 || now - updated > STALE_AFTER_S;
        update_row(i, &rows[i], now, have_time && updated != 0, stale);
    }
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
