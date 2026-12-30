#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "net.h"
#include "transit.h"
#include "transit_parse.h"  // oebb_vehicle_t
#include "ui.h"
#include "ui_internal.h"
#include "dir_reset.h"
#include "fermax_io.h"
#include "nvs.h"
#include "freertos/queue.h"
#include "ha_mqtt.h"
#include "mdi_icons.h"

// Montserrat Medium (SIL OFL 1.1, see fonts/OFL.txt), rendered at runtime with
// LVGL's TinyTTF so German characters (ä ö ü ß) work at any size.
extern const uint8_t font_ttf_start[] asm("_binary_Montserrat_Medium_ttf_start");
extern const uint8_t font_ttf_end[] asm("_binary_Montserrat_Medium_ttf_end");
// Material Design Icons (Pictogrammers, Apache 2.0, see fonts/MDI-LICENSE.txt) for the
// Home Assistant buttons; icons are chosen by name ("mdi:lightbulb"), see mdi_icons.c.
extern const uint8_t mdi_ttf_start[] asm("_binary_materialdesignicons_webfont_ttf_start");
extern const uint8_t mdi_ttf_end[] asm("_binary_materialdesignicons_webfont_ttf_end");

extern const lv_image_dsc_t img_sbahn_80;     // generated from assets/S-Bahn_Austria.svg
extern const lv_image_dsc_t img_u1_text;      // assets/wien_u1.svg: white "U1" lettering only
extern const lv_image_dsc_t img_u2_text;      // assets/wien_u2.svg: white "U2" lettering only
extern const lv_image_dsc_t img_o_text;       // assets/wien_o.svg: bold "O" in the same style
extern const lv_image_dsc_t img_oebb_logo;    // assets/oebb_logo.svg (from the ÖBB logo PDF)
extern const lv_image_dsc_t img_wl_logo;      // assets/wiener_linien_logo.svg
extern const lv_image_dsc_t img_airplane_22;  // generated from assets/airplane.svg
extern const lv_image_dsc_t img_cityjet_desiro;       // assets/cityjet_desiro.png (tools/png_to_lvgl.py)
extern const lv_image_dsc_t img_cityjet_doppelstock;  // assets/cityjet_doppelstock.png
extern const lv_image_dsc_t img_wien_type_u;          // assets/wien_type_u.png: U-Bahn type U (not step-free)
extern const lv_image_dsc_t img_wien_type_x;          // assets/wien_type_x.png: U-Bahn type X (step-free)

// Rows with a vehicle type icon in the long-press overview: ÖBB (Cityjet types) and the
// U-Bahn lines (type U / type X from the WL step-free flag).
static bool row_has_vehicle_icons(const board_row_cfg_t *cfg)
{
    return cfg->src == TRANSIT_SRC_OEBB || (cfg->src == TRANSIT_SRC_WL && cfg->badge[0] == 'U');
}

// The row's icons switched on in the settings (S-Bahn and U-Bahn separately).
static bool row_icons_enabled(const board_row_cfg_t *cfg)
{
    return cfg->src == TRANSIT_SRC_OEBB ? ui_sbahn_icons_enabled() : ui_ubahn_icons_enabled();
}

// Icon for one departure, NULL = none (icons off, type unknown, e.g. WL timetable entries).
static const lv_image_dsc_t *vehicle_icon(const board_row_cfg_t *cfg, const board_dep_t *d)
{
    if (!row_has_vehicle_icons(cfg) || !row_icons_enabled(cfg)) {
        return NULL;
    }
    if (cfg->src == TRANSIT_SRC_OEBB) {
        // Ruhezone -> double-deck Cityjet, otherwise Cityjet Desiro ML (see oebb_parse_mgate).
        return d->vehicle == OEBB_VEHICLE_CITYJET_DOPPELSTOCK ? &img_cityjet_doppelstock
               : d->vehicle == OEBB_VEHICLE_CITYJET_DESIRO    ? &img_cityjet_desiro
                                                              : NULL;
    }
    // WL: step-free ("_" under the time) = type X, not step-free ("." under the time) = type U.
    return d->barrier_free == 1 ? &img_wien_type_x : d->barrier_free == 0 ? &img_wien_type_u : NULL;
}

#define MAX_ROWS         8
#define STALE_AFTER_S    300        // data older than this is greyed out
#define CLOCK_AFTER_MIN  45         // detail view: further away = clock time ("16:25") instead of minutes
#define ROW_MAX_MIN      50         // home screen rows: minutes only, up to this far away
#define OVERVIEW_CLOSE_S (30 * 60)
#define OVERVIEW_TOP     128        // detail view starts below the header (clock + date)
#define ICON_DIM_OPA     LV_OPA_30  // overview: train icon behind a "+N" delay, or not reachable  // long-press overview closes by itself after 30 minutes

// --------------------------------------------------------------------------
// Minute cell: number (or "*" when departing now), low-floor marker below it
// (line = low-floor, dot = not; Wiener Linien only), real-time icon top-left.
// --------------------------------------------------------------------------

typedef struct {
    lv_obj_t *box;    // fixed-size cell; number, marker and icon are placed inside it
    lv_obj_t *num;
    lv_obj_t *mark;
    lv_obj_t *rt;
    lv_obj_t *plane;  // airport train: aeroplane icon at the number's bottom-left
    const lv_font_t *font;
    const lv_font_t *clock_font;  // smaller font for clock times ("16:25"), so they fit the cell
    int clock_after;              // minutes; further away: clock time (cancelled trains: always)
    int32_t w;        // cell width (known before the first layout, unlike lv_obj_get_width)
    int32_t h;        // cell height
    int32_t num_y;    // vertical offset of the number from centre
} min_cell_t;

typedef struct {
    lv_obj_t  *row;
    lv_obj_t  *label;
    lv_obj_t  *alert;       // warning triangle on the badge: the line has a disruption
    min_cell_t cell[BOARD_SHOW_DEPS];
    lv_obj_t  *empty;       // instead of the times: two lines, right-aligned
    lv_obj_t  *empty_title; //   "Nächste Abfahrt" / "keine Abfahrten" (small, grey)
    lv_obj_t  *empty_time;  //   "22:31" (minutes font, white; hidden for "keine Abfahrten")
    int        base;        // default direction right now: 0, or 1 while direction 0 has no departures
    int        manual_dir;  // direction chosen by tapping, -1 = none (follow base)
    int64_t    manual_at;   // monotonic seconds of the tap; expires after ui_dir_reset_minutes()
    int        dir;         // direction currently shown
} row_ui_t;

ui_fonts_t g_ui_font;
static row_ui_t s_rows[MAX_ROWS];
static size_t s_row_count;
static lv_obj_t *s_time;
static lv_obj_t *s_date;
static lv_obj_t *s_status;
static board_row_data_t *s_snapshot;  // PSRAM copy of the board data, refreshed every second
static bool s_star_phase;             // toggles every second: rotates the "departing now" asterisk

// Long-press overview (next departures of one row/direction).
static lv_obj_t *s_ov;
static size_t s_ov_row;
static int s_ov_dir;
static int64_t s_ov_opened;
static lv_obj_t *s_ov_item[BOARD_DETAIL_DEPS];
static lv_obj_t *s_ov_line[BOARD_DETAIL_DEPS];
static lv_obj_t *s_ov_train[BOARD_DETAIL_DEPS];  // train type image (ÖBB rows)
static lv_obj_t *s_ov_delay[BOARD_DETAIL_DEPS];  // "+N" minutes late, red (ÖBB rows)
static bool s_ov_cancelled[BOARD_DETAIL_DEPS];   // row shows a cancelled train: one strike line
static min_cell_t s_ov_cell[BOARD_DETAIL_DEPS];

// Cancelled train: one red line through the time and the train icon (drawn on top of the row,
// at the height where a strike-through of the time would be).
static void ov_strike_draw(lv_event_t *e)
{
    const int k = (int)(intptr_t)lv_event_get_user_data(e);
    if (!s_ov_cancelled[k]) {
        return;
    }
    const lv_obj_t *num = s_ov_cell[k].num;
    const lv_font_t *font = lv_obj_get_style_text_font(num, 0);
    lv_area_t t, end;
    lv_obj_get_coords(num, &t);
    end = t;
    if (s_ov_train[k] && !lv_obj_has_flag(s_ov_train[k], LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_get_coords(s_ov_train[k], &end);
    }
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(COLOR_ERROR);
    d.width = 4;
    d.round_start = 1;
    d.round_end = 1;
    d.p1.x = t.x1 - 4;
    d.p2.x = end.x2 + 2;
    d.p1.y = d.p2.y = t.y1 + (font->line_height - font->base_line) / 2 + 2;
    lv_draw_line(lv_event_get_layer(e), &d);
}
static lv_obj_t *s_ov_dest[BOARD_DETAIL_DEPS];
static lv_obj_t *s_ov_empty;
static lv_obj_t *s_ov_synced;
static transit_status_t s_tstatus;  // last transit status (refresh_cb), for the detail view
static lv_obj_t *s_ov_alert;        // warning triangle on the header badge
static lv_obj_t *s_ov_banner;       // yellow disruption banner at the bottom (scrolling text)
static lv_obj_t *s_ov_banner_lbl;

// What a detail-view line shows; the line is only rebuilt when this changes.
typedef struct {
    int64_t when;
    int     mins;
    int16_t delay;
    uint8_t vehicle;
    int8_t  barrier_free;
    bool    realtime, cancelled, unreachable, star;
    char    line[BOARD_LINE_LEN];
    char    dest[BOARD_DEST_LEN];
} ov_key_t;
static ov_key_t s_ov_key[BOARD_DETAIL_DEPS];
static bool s_ov_key_valid[BOARD_DETAIL_DEPS];  // "Zuletzt aktualisiert um 14:32:05 (vor 20 s)"

static const char *const WEEKDAY[] = { "Sonntag", "Montag", "Dienstag", "Mittwoch",
                                       "Donnerstag", "Freitag", "Samstag" };
static const char *const MONTH[] = { "Jänner", "Februar", "März", "April", "Mai", "Juni", "Juli",
                                     "August", "September", "Oktober", "November", "Dezember" };

// Kerning off: the per-letter-pair lookups (cache misses into the font's GPOS table) doubled
// the render time of text-heavy screens - scrolling Settings went from ~110 to ~55 ms/frame.
static lv_font_t *ttf(int px)
{
    lv_font_t *f = lv_tiny_ttf_create_data_ex(font_ttf_start, (size_t)(font_ttf_end - font_ttf_start), px,
                                              LV_FONT_KERNING_NONE, LV_TINY_TTF_CACHE_GLYPH_CNT);
    return f ? f : (lv_font_t *)&lv_font_montserrat_24;
}

static int64_t mono_s(void)
{
    return esp_timer_get_time() / 1000000;  // 64-bit, does not wrap like lv_tick_get()
}

static void make_unclickable(lv_obj_t *o)
{
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

static lv_obj_t *plain_container(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    make_unclickable(o);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    return o;
}

// Live data icon: Material Design "signal-variant" without its outermost ring, mirrored:
// radiating from the bottom-right corner to the top-left, away from the number. Drawn as
// arcs at the MDI geometry (24 grid: quarter disc r 4, rings r 8/12 two units wide),
// 1 unit = 1 px.
#define RT_ICON 13  // box size; the arcs' centre is its bottom-right pixel
#define RT_GAP  3   // between the icon's corner and the number (left of it)
#define RT_LIFT 1   // icon top above the number's text box

static void rt_icon_draw(lv_event_t *e)
{
    static const uint8_t radius[] = { 12, 8, 4 };
    static const uint8_t width[] = { 2, 2, 4 };  // the last one is the filled quarter disc
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target_obj(e), &a);
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.color = lv_color_hex(COLOR_REALTIME);
    d.center.x = a.x1 + RT_ICON - 1;
    d.center.y = a.y1 + RT_ICON - 1;
    d.start_angle = 180;  // left ...
    d.end_angle = 270;    // ... to top (LVGL angles run clockwise from 3 o'clock)
    for (size_t i = 0; i < sizeof(radius); i++) {
        d.radius = radius[i];
        d.width = width[i];
        lv_draw_arc(lv_event_get_layer(e), &d);
    }
}

static lv_obj_t *text_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);  // always explicit: theme colours are dark
    lv_label_set_text(l, text);
    return l;
}

static void min_cell_create(min_cell_t *c, lv_obj_t *parent, const lv_font_t *font,
                            const lv_font_t *clock_font, int32_t w, int32_t h, int32_t num_y)
{
    // Everything is positioned inside the fixed box (no floating/overflow), so the
    // real-time icon can never be clipped by a container edge.
    c->box = plain_container(parent);
    lv_obj_set_size(c->box, w, h);
    c->font = font;
    c->clock_font = clock_font;
    c->clock_after = CLOCK_AFTER_MIN;
    c->w = w;
    c->h = h;
    c->num_y = num_y;

    c->num = text_label(c->box, font, COLOR_TEXT, "");
    lv_obj_set_style_transform_pivot_x(c->num, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(c->num, lv_pct(50), 0);

    c->mark = plain_container(c->box);
    lv_obj_set_style_bg_opa(c->mark, LV_OPA_COVER, 0);

    c->rt = plain_container(c->box);
    lv_obj_set_size(c->rt, RT_ICON, RT_ICON);
    lv_obj_add_event_cb(c->rt, rt_icon_draw, LV_EVENT_DRAW_MAIN, NULL);

    c->plane = lv_image_create(c->box);
    lv_image_set_src(c->plane, &img_airplane_22);
    lv_obj_set_style_image_recolor_opa(c->plane, LV_OPA_COVER, 0);
    lv_obj_add_flag(c->plane, LV_OBJ_FLAG_HIDDEN);
}

static void min_cell_set(min_cell_t *c, const board_dep_t *d, int64_t now, bool muted, bool airport,
                         bool show_access)
{
    const int mins = (int)((d->when - now) / 60);
    muted |= d->cancelled;  // cancelled: grey (the detail view strikes time + icon through)
    const uint32_t color = muted ? COLOR_MUTED : d->delay > 0 ? COLOR_ERROR : COLOR_TEXT;  // red = late
    // Far away or cancelled: departure time instead of countdown (cancelled: the planned one).
    const bool clock = mins > c->clock_after || d->cancelled;
    const lv_font_t *font = clock ? c->clock_font : c->font;
    char text[12];  // fits any int

    if (lv_obj_get_style_text_font(c->num, 0) != font) {
        lv_obj_set_style_text_font(c->num, font, 0);
    }
    if (clock) {
        const time_t t = (time_t)d->when;
        struct tm tm;
        localtime_r(&t, &tm);
        snprintf(text, sizeof(text), "%02d:%02d", tm.tm_hour, tm.tm_min);
        lv_obj_set_style_transform_rotation(c->num, 0, 0);
        lv_obj_set_style_translate_y(c->num, 0, 0);
    } else if (mins <= 0) {
        // Departing now: an asterisk that alternates between two orientations (like WienMobil).
        strcpy(text, "*");
        lv_obj_set_style_transform_rotation(c->num, s_star_phase ? 300 : 0, 0);
        lv_obj_set_style_translate_y(c->num, 8, 0);  // the font's asterisk sits high: centre it
    } else {
        snprintf(text, sizeof(text), "%d", mins);
        lv_obj_set_style_transform_rotation(c->num, 0, 0);
        lv_obj_set_style_translate_y(c->num, 0, 0);
    }
    lv_label_set_text(c->num, text);
    lv_obj_set_style_text_color(c->num, lv_color_hex(color), 0);

    // Lay out from the text size: number right-aligned, marker centred under the digits
    // (just below the baseline), real-time icon at the number's top-left.
    lv_point_t sz;
    lv_text_get_size(&sz, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    // Clock times sit on the same baseline as the minute numbers would.
    const int32_t top = clock ? (c->h - lv_font_get_line_height(c->font)) / 2 + c->num_y +
                                    (int32_t)(c->font->line_height - c->font->base_line) -
                                    (int32_t)(font->line_height - font->base_line)
                              : (c->h - sz.y) / 2 + c->num_y;
    const int32_t baseline = top + sz.y - font->base_line;

    // gw = width of the "glyph slot" the marker is centred under; inset = gap to the right
    // edge. The asterisk gets a fixed slot as wide as the underline, centred over it, plus a
    // small inset so its rotated arms aren't clipped at the cell edge.
    int32_t gw = sz.x;
    int32_t inset = 0;
    if (mins <= 0) {
        gw = 36;
        inset = 4;
        lv_obj_set_width(c->num, gw);
        lv_obj_set_style_text_align(c->num, LV_TEXT_ALIGN_CENTER, 0);
    } else {
        lv_obj_set_width(c->num, LV_SIZE_CONTENT);
        lv_obj_set_style_text_align(c->num, LV_TEXT_ALIGN_AUTO, 0);
    }
    lv_obj_align(c->num, LV_ALIGN_TOP_RIGHT, -inset, top);

    if (d->barrier_free < 0 || !show_access) {
        lv_obj_add_flag(c->mark, LV_OBJ_FLAG_HIDDEN);  // unknown (OEBB) or switched off for the row
    } else {
        const int32_t mw = d->barrier_free ? 30 : 8;   // low-floor: line, otherwise: dot
        const int32_t mh = d->barrier_free ? 4 : 8;
        lv_obj_remove_flag(c->mark, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(c->mark, lv_color_hex(color), 0);
        lv_obj_set_size(c->mark, mw, mh);
        lv_obj_set_style_radius(c->mark, d->barrier_free ? 2 : LV_RADIUS_CIRCLE, 0);
        lv_obj_align(c->mark, LV_ALIGN_TOP_RIGHT, -(inset + (gw - mw) / 2), baseline + 5);
    }

    if (d->realtime && !muted) {
        lv_obj_remove_flag(c->rt, LV_OBJ_FLAG_HIDDEN);
        const int32_t icon_w = RT_ICON + RT_GAP - 1;
        // Left of the number or clock time, at its top - but never past the cell's left edge
        // (it would be clipped).
        const int32_t room = c->w - icon_w;
        const int32_t x = LV_MIN(inset + gw + RT_GAP, room + RT_GAP - 1);
        // Clearly no room beside the text (clock time in a narrow home-screen cell): a bit
        // higher, so the icon doesn't cover the first digit. A few px of overlap (wide numbers
        // like 20, 24, 40 in the 80 px cell) only touch the digit's side bearing: same height
        // as everywhere else, so the icon doesn't jump.
        const int32_t overlap = inset + gw + 1 - room;
        lv_obj_align(c->rt, LV_ALIGN_TOP_RIGHT, -x, LV_MAX(0, top - (overlap > 6 ? 12 : RT_LIFT)));
    } else {
        lv_obj_add_flag(c->rt, LV_OBJ_FLAG_HIDDEN);
    }

    if (airport) {
        lv_obj_remove_flag(c->plane, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_image_recolor(c->plane, lv_color_hex(color), 0);
        lv_obj_align(c->plane, LV_ALIGN_TOP_RIGHT, -LV_MIN(inset + gw + 1, c->w - 22),
                     baseline - 22);
    } else {
        lv_obj_add_flag(c->plane, LV_OBJ_FLAG_HIDDEN);
    }
}

// Official Wiener Linien lettering for a line badge (instead of text), NULL = text badge.
static const lv_image_dsc_t *badge_lettering(const char *badge)
{
    return strcmp(badge, "U1") == 0   ? &img_u1_text
           : strcmp(badge, "U2") == 0 ? &img_u2_text
           : strcmp(badge, "O") == 0  ? &img_o_text
                                      : NULL;
}

/**
 * Line badge, 96x80: a rounded rectangle in the line colour with the line name (U1/U2: the
 * official lettering; wider if it would not fit), or a logo image when the row configures
 * one (S-Bahn).
 */
// --------------------------------------------------------------------------
// Disruption warning: triangle with "!" (badge corner: yellow on a dark outline; banner:
// dark on the yellow background)
// --------------------------------------------------------------------------

#define COLOR_ALERT    0xFFCC00
#define COLOR_ALERT_FG 0x111111
#define ALERT_W        36
#define ALERT_H        32
#define BANNER_SPEED   90  // px per second

static void alert_tri_draw(lv_event_t *e)
{
    const bool on_banner = (bool)(intptr_t)lv_event_get_user_data(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target_obj(e), &a);
    const int32_t cx = (a.x1 + a.x2) / 2;

    lv_draw_triangle_dsc_t t;
    lv_draw_triangle_dsc_init(&t);
    int32_t inset = 0;
    if (!on_banner) {
        // Dark outline, so the yellow stands out on any badge colour.
        t.color = lv_color_hex(COLOR_ROW);
        t.p[0].x = cx, t.p[0].y = a.y1;
        t.p[1].x = a.x2, t.p[1].y = a.y2;
        t.p[2].x = a.x1, t.p[2].y = a.y2;
        lv_draw_triangle(layer, &t);
        inset = 3;
    }
    t.color = lv_color_hex(on_banner ? COLOR_ALERT_FG : COLOR_ALERT);
    t.p[0].x = cx, t.p[0].y = a.y1 + inset * 2;
    t.p[1].x = a.x2 - inset * 3 / 2, t.p[1].y = a.y2 - inset;
    t.p[2].x = a.x1 + inset * 3 / 2, t.p[2].y = a.y2 - inset;
    lv_draw_triangle(layer, &t);

    // "!": bar and dot.
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = lv_color_hex(on_banner ? COLOR_ALERT : COLOR_ALERT_FG);
    r.radius = 2;
    const lv_area_t bar = {cx - 2, a.y1 + inset + 11, cx + 1, a.y2 - inset - 10};
    const lv_area_t dot = {cx - 2, a.y2 - inset - 7, cx + 1, a.y2 - inset - 4};
    lv_draw_rect(layer, &r, &bar);
    lv_draw_rect(layer, &r, &dot);
}

static lv_obj_t *alert_icon_create(lv_obj_t *parent, bool on_banner)
{
    lv_obj_t *o = plain_container(parent);
    lv_obj_set_size(o, ALERT_W, ALERT_H);
    lv_obj_add_event_cb(o, alert_tri_draw, LV_EVENT_DRAW_MAIN, (void *)(intptr_t)on_banner);
    return o;
}

// Hidden triangle at the badge's bottom-right corner, slightly outside it. A sibling of the
// badge, not a child: LVGL redraws a child only within its parent's area, so the part
// outside the badge would stay blank.
static lv_obj_t *badge_alert_create(lv_obj_t *badge)
{
    lv_obj_t *o = alert_icon_create(lv_obj_get_parent(badge), false);
    lv_obj_add_flag(o, LV_OBJ_FLAG_FLOATING);  // not part of the parent's flex layout
    lv_obj_align_to(o, badge, LV_ALIGN_BOTTOM_RIGHT, 10, 10);
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    return o;
}

// Set a label's text only when it differs: every set redraws the label (and, in the detail
// view, a redraw each second makes the scrolling banner stutter).
static void set_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

static void show_if(lv_obj_t *o, bool show)
{
    if (show == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_set_flag(o, LV_OBJ_FLAG_HIDDEN, !show);
    }
}

static lv_obj_t *create_badge(lv_obj_t *parent, const board_row_cfg_t *cfg)
{
    lv_obj_t *badge = plain_container(parent);
    lv_obj_set_size(badge, 96, 80);

    if (cfg->badge_icon && strcmp(cfg->badge_icon, "sbahn") == 0) {
        lv_obj_t *img = lv_image_create(badge);
        lv_image_set_src(img, &img_sbahn_80);
        lv_obj_center(img);
        return badge;
    }

    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(badge, 16, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(cfg->badge_bg), 0);
    const lv_image_dsc_t *lettering = badge_lettering(cfg->badge);
    if (lettering) {
        lv_obj_set_width(badge, LV_MAX(96, (int32_t)lettering->header.w + 24));
        lv_obj_t *img = lv_image_create(badge);
        lv_image_set_src(img, lettering);
        lv_obj_center(img);
        return badge;
    }
    lv_obj_t *lbl = text_label(badge, g_ui_font.badge, cfg->badge_fg, cfg->badge);
    lv_obj_center(lbl);
    return badge;
}

// Operator logo (ÖBB / Wiener Linien), directly on the panel.
static void create_operator_logo(lv_obj_t *parent, const board_row_cfg_t *cfg)
{
    lv_obj_t *img = lv_image_create(parent);
    lv_image_set_src(img, cfg->src == TRANSIT_SRC_OEBB ? &img_oebb_logo : &img_wl_logo);
}

// --------------------------------------------------------------------------
// Long-press overview: next BOARD_DETAIL_DEPS departures with line + destination
// --------------------------------------------------------------------------

static lv_timer_t *s_refresh_timer;

static void overview_close(void)
{
    if (s_ov) {
        lv_obj_delete_async(s_ov);  // may run inside the overlay's own click event
        s_ov = NULL;
        if (s_refresh_timer) {
            lv_timer_ready(s_refresh_timer);  // rows paused while it was open: update them now
        }
    }
}

static void on_overview_clicked(lv_event_t *e)
{
    overview_close();
}

static void overview_update(int64_t now, bool have_time, const transit_status_t *st)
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
    // Disruption: banner at the bottom, which takes the place of the last departure.
    const char *alert = s_snapshot[s_ov_row].alert;
    const bool has_alert = alert[0] != '\0';
    const int max = has_alert ? BOARD_DETAIL_DEPS - 1 : BOARD_DETAIL_DEPS;
    // Everything still to come (min 0); the ones that can't be reached on foot are grey.
    const int n = have_time ? board_detail_deps(&s_snapshot[s_ov_row].dir[s_ov_dir], now, deps, max) : 0;
    for (int k = 0; k < BOARD_DETAIL_DEPS; k++) {
        if (k >= n) {
            show_if(s_ov_item[k], false);
            s_ov_key_valid[k] = false;
            continue;
        }
        show_if(s_ov_item[k], true);
        // Can't be reached on foot any more: time, train icon and delay greyed out.
        const bool unreachable = deps[k]->when - now < (int64_t)g_board_min_minutes * 60;
        ov_key_t key;
        memset(&key, 0, sizeof(key));
        key.when = deps[k]->when;
        key.mins = (int)((deps[k]->when - now) / 60);
        key.delay = deps[k]->delay;
        key.vehicle = deps[k]->vehicle;
        key.barrier_free = deps[k]->barrier_free;
        key.realtime = deps[k]->realtime;
        key.cancelled = deps[k]->cancelled;
        key.unreachable = unreachable;
        key.star = key.mins <= 0 && s_star_phase;  // "departing now" asterisk alternates
        memcpy(key.line, deps[k]->line, sizeof(key.line));
        memcpy(key.dest, deps[k]->dest, sizeof(key.dest));
        if (s_ov_key_valid[k] && memcmp(&key, &s_ov_key[k], sizeof(key)) == 0) {
            continue;  // unchanged: leave it alone (no redraw)
        }
        s_ov_key[k] = key;
        s_ov_key_valid[k] = true;
        if (s_ov_line[k]) {
            // S-Bahn lines in the row colour, regional trains (REX ...) in OEBB red.
            const bool sbahn = deps[k]->line[0] == 'S';
            set_text(s_ov_line[k], deps[k]->line[0] ? deps[k]->line : cfg->badge);
            lv_obj_set_style_bg_color(lv_obj_get_parent(s_ov_line[k]),
                                      lv_color_hex(sbahn ? cfg->badge_bg : COLOR_OEBB_RED), 0);
        }
        if (s_ov_train[k]) {
            const lv_image_dsc_t *icon = vehicle_icon(cfg, deps[k]);
            // Late trains (ÖBB): "+N" in red on top of the dimmed icon, or on its own at the
            // right when the type is unknown. Not reachable: icon dimmed, "+N" grey.
            // Cancelled: dimmed icon; one strike through time and icon (ov_strike_draw).
            const bool cancelled = deps[k]->cancelled;
            const bool late = deps[k]->delay > 0 && !cancelled;
            if (icon) {
                lv_image_set_src(s_ov_train[k], icon);
                lv_obj_set_style_image_opa(s_ov_train[k], late || unreachable || cancelled ? ICON_DIM_OPA : LV_OPA_COVER, 0);
                lv_obj_remove_flag(s_ov_train[k], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_ov_train[k], LV_OBJ_FLAG_HIDDEN);
            }
            if (late) {
                lv_label_set_text_fmt(s_ov_delay[k], "+%d", deps[k]->delay);
                lv_obj_set_style_text_color(s_ov_delay[k], lv_color_hex(unreachable ? COLOR_MUTED : COLOR_ERROR), 0);
                lv_obj_align(s_ov_delay[k], icon ? LV_ALIGN_CENTER : LV_ALIGN_RIGHT_MID, 0, 0);  // the icon fills the slot
                lv_obj_remove_flag(s_ov_delay[k], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_ov_delay[k], LV_OBJ_FLAG_HIDDEN);
            }
        }
        set_text(s_ov_dest[k], deps[k]->dest);
        if (s_ov_cancelled[k] != deps[k]->cancelled) {
            s_ov_cancelled[k] = deps[k]->cancelled;
            lv_obj_invalidate(s_ov_item[k]);
        }
        min_cell_set(&s_ov_cell[k], deps[k], now, unreachable, board_dep_to_airport(deps[k], cfg->airport_lines),
                     !cfg->hide_access);
    }
    show_if(s_ov_empty, n == 0);

    show_if(s_ov_alert, has_alert);
    show_if(s_ov_banner, has_alert);
    if (has_alert && strcmp(lv_label_get_text(s_ov_banner_lbl), alert) != 0) {
        // Constant scroll speed: the duration covers the whole text width (set before the text,
        // which restarts the animation - so only when the text changes).
        lv_point_t sz;
        lv_text_get_size(&sz, alert, g_ui_font.body, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        lv_obj_set_style_anim_duration(s_ov_banner_lbl, (uint32_t)(sz.x + 60) * 1000 / BANNER_SPEED, 0);
        lv_label_set_text(s_ov_banner_lbl, alert);
    }

    // When this row's source last delivered data.
    const int64_t updated = cfg->src == TRANSIT_SRC_WL ? st->wl_updated : st->oebb_updated;
    char buf[64];
    if (updated == 0 || !have_time) {
        snprintf(buf, sizeof(buf), "Noch keine Daten");
    } else {
        const time_t t = (time_t)updated;
        struct tm tm;
        localtime_r(&t, &tm);
        const int64_t ago = now > updated ? now - updated : 0;
        if (ago < 60) {
            snprintf(buf, sizeof(buf), "Zuletzt aktualisiert um %02d:%02d:%02d (vor %d s)", tm.tm_hour, tm.tm_min,
                     tm.tm_sec, (int)ago);
        } else {
            snprintf(buf, sizeof(buf), "Zuletzt aktualisiert um %02d:%02d:%02d (vor %d min)", tm.tm_hour,
                     tm.tm_min, tm.tm_sec, (int)(ago / 60));
        }
    }
    set_text(s_ov_synced, buf);
    const bool stale = updated == 0 || now - updated > STALE_AFTER_S;
    const lv_color_t sync_color = lv_color_hex(stale ? COLOR_ERROR : COLOR_MUTED);
    if (!lv_color_eq(lv_obj_get_style_text_color(s_ov_synced, 0), sync_color)) {
        lv_obj_set_style_text_color(s_ov_synced, sync_color, 0);
    }
}

static void overview_open(size_t i)
{
    overview_close();
    const board_row_cfg_t *cfg = &g_board_rows[i];
    s_ov_row = i;
    s_ov_dir = s_rows[i].dir;
    s_ov_opened = mono_s();
    memset(s_ov_key_valid, 0, sizeof(s_ov_key_valid));

    // Overlay on the top layer below the header, so the clock stays visible; a tap on it closes it.
    s_ov = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_ov, lv_pct(100), lv_display_get_vertical_resolution(NULL) - OVERVIEW_TOP);
    lv_obj_set_pos(s_ov, 0, OVERVIEW_TOP);
    lv_obj_remove_flag(s_ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_ov, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_ov, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ov, 0, 0);
    lv_obj_set_style_radius(s_ov, 0, 0);
    lv_obj_set_style_pad_all(s_ov, 0, 0);
    lv_obj_add_event_cb(s_ov, on_overview_clicked, LV_EVENT_CLICKED, NULL);

    // Rest of the screen below the clock: 15 departures of 60 px with header and sync line.
    lv_obj_t *panel = lv_obj_create(s_ov);
    make_unclickable(panel);  // taps fall through to the overlay -> close
    lv_obj_set_size(panel, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(panel, lv_color_hex(COLOR_ROW), 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 0, 0);
    lv_obj_set_style_pad_all(panel, 20, 0);
    lv_obj_set_style_pad_row(panel, 4, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);

    // Header: line badge + direction.
    lv_obj_t *head = plain_container(panel);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(head, 20, 0);
    lv_obj_set_style_pad_bottom(head, 24, 0);  // some air between the title line and the list
    s_ov_alert = badge_alert_create(create_badge(head, cfg));
    lv_obj_t *title = text_label(head, g_ui_font.title, COLOR_TEXT, "");
    lv_obj_set_flex_grow(title, 1);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(title, cfg->dir[s_ov_dir].label);
    create_operator_logo(head, cfg);  // top right

    // Departure lines: [S3]  Hollabrunn ....... (rt) 12
    for (int k = 0; k < BOARD_DETAIL_DEPS; k++) {
        lv_obj_t *item = plain_container(panel);
        lv_obj_set_size(item, lv_pct(100), 60);
        lv_obj_set_flex_flow(item, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(item, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(item, 16, 0);
        s_ov_item[k] = item;

        // Per-departure line tag only where it varies (S-Bahn: S1, S2, ...). Wiener Linien
        // rows are a single line, already shown in the header badge.
        s_ov_line[k] = NULL;
        s_ov_train[k] = NULL;
        s_ov_delay[k] = NULL;
        s_ov_cancelled[k] = false;
        lv_obj_add_event_cb(item, ov_strike_draw, LV_EVENT_DRAW_POST, (void *)(intptr_t)k);
        if (cfg->src == TRANSIT_SRC_OEBB) {
            lv_obj_t *lb = plain_container(item);
            lv_obj_set_size(lb, 100, 46);
            lv_obj_set_style_radius(lb, 10, 0);
            lv_obj_set_style_bg_opa(lb, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(lb, lv_color_hex(cfg->badge_bg), 0);
            s_ov_line[k] = text_label(lb, g_ui_font.body, cfg->badge_fg, "");
            lv_obj_center(s_ov_line[k]);
        }

        s_ov_dest[k] = text_label(item, g_ui_font.body, COLOR_TEXT, "");
        lv_obj_set_flex_grow(s_ov_dest[k], 1);
        lv_label_set_long_mode(s_ov_dest[k], LV_LABEL_LONG_MODE_DOTS);

        // Clock times in the same font as the minutes; wide enough for "17:51" plus the live icon.
        min_cell_create(&s_ov_cell[k], item, g_ui_font.label, g_ui_font.label, 116, 60, -3);

        if (row_has_vehicle_icons(cfg) && row_icons_enabled(cfg)) {
            // Far right, after the minutes: vehicle type icon, with "+N" on top when late
            // (ÖBB; fixed-width slot, right-aligned). Icons off: no slot, the minutes stay at
            // the right edge and a delay shows only as the red time.
            lv_obj_t *slot = plain_container(item);
            const int32_t icon_w = cfg->src == TRANSIT_SRC_OEBB
                                       ? LV_MAX(img_cityjet_doppelstock.header.w, img_cityjet_desiro.header.w)
                                       : LV_MAX(img_wien_type_u.header.w, img_wien_type_x.header.w);
            lv_obj_set_size(slot, icon_w, 46);
            s_ov_train[k] = lv_image_create(slot);
            lv_obj_align(s_ov_train[k], LV_ALIGN_RIGHT_MID, 0, 0);
            lv_obj_add_flag(s_ov_train[k], LV_OBJ_FLAG_HIDDEN);
            s_ov_delay[k] = text_label(slot, g_ui_font.label, COLOR_ERROR, "");
            lv_obj_align(s_ov_delay[k], LV_ALIGN_RIGHT_MID, 0, 0);
            lv_obj_add_flag(s_ov_delay[k], LV_OBJ_FLAG_HIDDEN);
        }
    }

    const char *next = cfg->dir[s_ov_dir].next_service;
    s_ov_empty = text_label(panel, g_ui_font.body, COLOR_MUTED, "Keine Abfahrten in dieser Richtung");
    if (next) {
        lv_label_set_text_fmt(s_ov_empty, "Nächste Abfahrt: %s", next);
    }
    s_ov_synced = text_label(panel, g_ui_font.small, COLOR_MUTED, "");
    lv_obj_set_style_pad_top(s_ov_synced, 8, 0);

    // Disruption banner, pinned to the bottom (outside the flex layout): one line of text
    // scrolling from right to left.
    s_ov_banner = plain_container(panel);
    lv_obj_add_flag(s_ov_banner, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(s_ov_banner, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_align(s_ov_banner, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(s_ov_banner, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_ov_banner, lv_color_hex(COLOR_ALERT), 0);
    lv_obj_set_style_radius(s_ov_banner, 12, 0);
    lv_obj_set_style_pad_hor(s_ov_banner, 16, 0);
    lv_obj_set_style_pad_ver(s_ov_banner, 10, 0);
    lv_obj_set_style_pad_column(s_ov_banner, 14, 0);
    lv_obj_set_flex_flow(s_ov_banner, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_ov_banner, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    alert_icon_create(s_ov_banner, true);
    s_ov_banner_lbl = text_label(s_ov_banner, g_ui_font.body, COLOR_ALERT_FG, "");
    lv_obj_set_flex_grow(s_ov_banner_lbl, 1);
    lv_label_set_long_mode(s_ov_banner_lbl, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_obj_add_flag(s_ov_banner, LV_OBJ_FLAG_HIDDEN);

    overview_update((int64_t)time(NULL), net_time_synced(), &s_tstatus);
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
    r->manual_dir = dir_reset_tap(r->dir, r->base, ui_dir_reset_minutes());
    r->manual_at = mono_s();
    row_apply_dir(i, false);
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
    // Tap = other direction; hold = overview of the next departures.
    // SHORT_CLICKED (not CLICKED) so releasing after a long press doesn't also switch.
    lv_obj_add_event_cb(r->row, on_row_clicked, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)i);
    lv_obj_add_event_cb(r->row, on_row_long_pressed, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)i);

    r->alert = badge_alert_create(create_badge(r->row, cfg));

    r->label = text_label(r->row, g_ui_font.label, COLOR_TEXT, "");
    lv_obj_set_flex_grow(r->label, 1);
    // One or two lines high (see label_fit): long names wrap once, beyond that "...".
    lv_obj_set_height(r->label, lv_font_get_line_height(g_ui_font.label));
    lv_label_set_long_mode(r->label, LV_LABEL_LONG_MODE_DOTS);

    for (int k = 0; k < BOARD_SHOW_DEPS; k++) {
        // Fixed-width cell, number right-aligned in it: keeps the three times evenly spaced and
        // leaves room for the live / aeroplane icons left of two-digit numbers.
        min_cell_create(&r->cell[k], r->row, g_ui_font.minutes, g_ui_font.small, 80, 110, -4);
        r->cell[k].clock_after = ROW_MAX_MIN;  // rows only show departures up to here: always minutes
    }

    r->empty = plain_container(r->row);
    lv_obj_set_size(r->empty, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r->empty, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(r->empty, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_row(r->empty, 0, 0);
    r->empty_title = text_label(r->empty, g_ui_font.small, COLOR_MUTED, "keine Abfahrten");
    r->empty_time = text_label(r->empty, g_ui_font.minutes, COLOR_TEXT, "");
    lv_obj_add_flag(r->empty_time, LV_OBJ_FLAG_HIDDEN);

    r->base = 0;
    r->manual_dir = -1;
    row_apply_dir(i, true);
}

static void update_row(size_t i, const board_row_data_t *data, int64_t now, bool have_time, bool stale)
{
    row_ui_t *r = &s_rows[i];
    const board_dep_t *deps[BOARD_SHOW_DEPS];
    show_if(r->alert, data->alert[0] != '\0');

    // Default direction: the configured one (0), unless it has nothing reachable while the
    // opposite does (e.g. S-Bahn to Rennweg during the Stammstrecke closure). Re-evaluated
    // every second, so it switches back as soon as direction 0 has departures again.
    if (have_time) {
        const char *pfx = g_board_rows[i].row_prefix;
        const bool has0 = board_next_deps_prefix(&data->dir[0], now, g_board_min_minutes, pfx, deps, 1) > 0;
        const bool has1 = board_next_deps_prefix(&data->dir[1], now, g_board_min_minutes, pfx, deps, 1) > 0;
        r->base = (!has0 && has1) ? 1 : 0;
    }
    if (r->manual_dir >= 0 && dir_reset_due(mono_s() - r->manual_at, ui_dir_reset_minutes())) {
        r->manual_dir = -1;  // back to the automatic default after the configured time
    }
    row_apply_dir(i, false);

    const int n = have_time ? board_next_deps_prefix(&data->dir[r->dir], now, g_board_min_minutes,
                                                     g_board_rows[i].row_prefix, deps, BOARD_SHOW_DEPS)
                            : 0;
    // The row shows minutes only: departures more than ROW_MAX_MIN away are left out
    // (the detail view has them, with their clock time beyond CLOCK_AFTER_MIN).
    int shown = 0;
    while (shown < n && (deps[shown]->when - now) / 60 <= ROW_MAX_MIN) {
        shown++;
    }
    for (int k = 0; k < BOARD_SHOW_DEPS; k++) {
        if (k < shown) {
            lv_obj_remove_flag(r->cell[k].box, LV_OBJ_FLAG_HIDDEN);
            min_cell_set(&r->cell[k], deps[k], now, stale,
                         board_dep_to_airport(deps[k], g_board_rows[i].airport_lines),
                         !g_board_rows[i].hide_access);
        } else {
            lv_obj_add_flag(r->cell[k].box, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (shown > 0) {
        lv_obj_add_flag(r->empty, LV_OBJ_FLAG_HIDDEN);
    } else {
        // Nothing within ROW_MAX_MIN: when the next one goes (two lines: "Nächste Abfahrt",
        // then the time in the minutes font), or that there is none.
        const char *title = "keine Abfahrten";
        const char *next = g_board_rows[i].dir[r->dir].next_service;
        if (n == 0 && next) {
            // No trains at all in this direction (line closure): fixed text, e.g. "Oktober 2027".
            if (strcmp(lv_label_get_text(r->empty_time), next) != 0) {
                lv_label_set_text(r->empty_time, next);
            }
            lv_obj_set_style_text_color(r->empty_time, lv_color_hex(COLOR_TEXT), 0);
            lv_obj_remove_flag(r->empty_time, LV_OBJ_FLAG_HIDDEN);
            title = "Nächste Abfahrt";
        } else if (n > 0) {
            const time_t t = (time_t)deps[0]->when;
            struct tm tm;
            localtime_r(&t, &tm);
            char hhmm[8];
            snprintf(hhmm, sizeof(hhmm), "%d:%02d", tm.tm_hour, tm.tm_min);
            if (strcmp(lv_label_get_text(r->empty_time), hhmm) != 0) {
                lv_label_set_text(r->empty_time, hhmm);
            }
            lv_obj_set_style_text_color(r->empty_time, lv_color_hex(stale ? COLOR_MUTED : COLOR_TEXT), 0);
            lv_obj_remove_flag(r->empty_time, LV_OBJ_FLAG_HIDDEN);
            title = "Nächste Abfahrt";
        } else {
            lv_obj_add_flag(r->empty_time, LV_OBJ_FLAG_HIDDEN);
        }
        if (strcmp(lv_label_get_text(r->empty_title), title) != 0) {
            lv_label_set_text(r->empty_title, title);
        }
        lv_obj_remove_flag(r->empty, LV_OBJ_FLAG_HIDDEN);
    }

    // Row text: the destination of the next departure shown (per direction config), else the
    // fixed direction name. E.g. U1 "Alaudagasse"/"Oberlaa"; S-Bahn south "Meidling" unless
    // the next train is an S7/REX 7 to the airport.
    const board_dir_cfg_t *dc = &g_board_rows[i].dir[r->dir];
    const char *text = dc->label;
    if (n > 0 && dc->dest_label_lines && deps[0]->dest[0] &&
        (strcmp(dc->dest_label_lines, "*") == 0 || board_product_matches(deps[0]->line, dc->dest_label_lines))) {
        text = deps[0]->dest;
    }
    if (strcmp(lv_label_get_text(r->label), text) != 0) {
        lv_label_set_text(r->label, text);
    }
    // Height: one line if the text fits, otherwise two (DOTS shortens anything beyond).
    // Measured each time because the label's width is only known after the first layout.
    const int32_t line_h = lv_font_get_line_height(g_ui_font.label);
    const int32_t avail = lv_obj_get_content_width(r->label);
    if (avail > 0) {
        lv_point_t sz;
        lv_text_get_size(&sz, text, g_ui_font.label, 0, 0, avail, LV_TEXT_FLAG_NONE);
        const int32_t want = sz.y > line_h ? 2 * line_h : line_h;
        if (lv_obj_get_height(r->label) != want) {
            lv_obj_set_height(r->label, want);
        }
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
        snprintf(buf, sizeof(buf), "Kein WLAN eingerichtet: Uhrzeit gedrückt halten für Einstellungen");
        break;
    case NET_STATE_CONNECTING:
        snprintf(buf, sizeof(buf), net_reason_is_auth_failure(ns.last_reason) && ns.failed_attempts > 0
                                       ? "WLAN-Verbindung fehlgeschlagen: Passwort in den Einstellungen prüfen"
                                       : "WLAN verbindet …");
        break;
    case NET_STATE_CONNECTED:
    default:
        if (!have_time) {
            snprintf(buf, sizeof(buf), "Warte auf Uhrzeit …");
        } else if (st->wl_updated == 0 && st->oebb_updated == 0) {
            snprintf(buf, sizeof(buf), "Lade Abfahrten …");
        } else {
            // Only say something when data is missing or old; normally the line stays hidden.
            const bool wl_bad = st->wl_updated == 0 || now - st->wl_updated > 120;
            const bool ob_bad = st->oebb_updated == 0 || now - st->oebb_updated > 240;
            if (!wl_bad && !ob_bad) {
                show_if(s_status, false);
                return;
            }
            snprintf(buf, sizeof(buf), "Keine aktuellen Daten von %s",
                     wl_bad && ob_bad ? "Wiener Linien und ÖBB" : (wl_bad ? "Wiener Linien" : "ÖBB"));
        }
        break;
    }
    set_text(s_status, buf);
    show_if(s_status, true);
}

static void controls_update(void);

static void refresh_cb(lv_timer_t *t)
{
    // Runs inside the LVGL task: no extra display lock needed.
    const bool have_time = net_time_synced();
    const int64_t now = (int64_t)time(NULL);
    s_star_phase = !s_star_phase;

    if (have_time) {
        struct tm tm;
        const time_t tt = (time_t)now;
        localtime_r(&tt, &tm);
        char buf[64];
        snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
        set_text(s_time, buf);
        snprintf(buf, sizeof(buf), "%s, %d. %s %d", WEEKDAY[tm.tm_wday], tm.tm_mday, MONTH[tm.tm_mon],
                 tm.tm_year + 1900);
        set_text(s_date, buf);
    } else {
        set_text(s_time, "--:--");
        set_text(s_date, "");
    }

    transit_status_t st;
    transit_snapshot(s_snapshot, MAX_ROWS, &st);

    // Rows only while visible: under the detail view their updates would still be redrawn.
    for (size_t i = 0; i < s_row_count && s_ov == NULL; i++) {
        const bool wl = g_board_rows[i].src == TRANSIT_SRC_WL;
        const int64_t updated = wl ? st.wl_updated : st.oebb_updated;
        const bool stale = updated == 0 || now - updated > STALE_AFTER_S;
        update_row(i, &s_snapshot[i], now, have_time && updated != 0, stale);
    }
    s_tstatus = st;
    overview_update(now, have_time, &st);
    controls_update();
    ui_brightness_tick();
    update_status(&st, now, have_time);
}

// --------------------------------------------------------------------------

// --------------------------------------------------------------------------
// Intercom controls: door opener and bell button (Fermax buzzer + Zigbee doorbell)
// --------------------------------------------------------------------------

extern const lv_image_dsc_t img_door_64;      // generated from assets/door_open.svg

static lv_obj_t *s_door_btn;
static int64_t s_door_open_until;  // ms; button stays green while the opener pulse runs
static lv_obj_t *s_bell_btn;
static lv_obj_t *s_buzzer_icon, *s_doorbell_icon;  // Material Design Icons glyph labels on the button
// UTF-8 of mdi:alarm-bell (buzzer in the intercom; MDI has no "-off" variant, the slash is drawn by
// icon_strike_cb) and mdi:bell / mdi:bell-off (doorbell)
static char s_glyph_buzzer[5], s_glyph_bell[5], s_glyph_bell_off[5];
static bool s_buzzer_on = true;    // Fermax buzzer rings (not muted by OC2)
static bool s_doorbell_on = true;  // Zigbee doorbell: only a state, Home Assistant switches the device
static lv_obj_t *s_bell_popup;     // long press: one icon button each
static lv_obj_t *s_pop_buzzer_btn, *s_pop_doorbell_btn;
static lv_obj_t *s_pop_buzzer_icon, *s_pop_doorbell_icon;
static const lv_font_t *s_mdi_bell;

static lv_obj_t *control_button(lv_obj_t *parent, uint32_t bg, lv_event_cb_t cb);

#define BELL_ICON_PX  72   // bell button: two icons, about as big as the 64 px door image (MDI glyphs have padding)
// Centre of the 24-unit icon grid relative to the label's centre, in 1/1000 of the font size.
#define STRIKE_DX (-14)
#define STRIKE_DY 0

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void door_open(void)
{
    if (fermax_io_door_pulse(0) == ESP_OK) {
        // Green for at least 2 s (or the whole pulse, if longer) as feedback.
        s_door_open_until = now_ms() + LV_MAX(2000, CONFIG_FERMAX_DOOR_PULSE_DEFAULT_MS);
        lv_obj_set_style_bg_color(s_door_btn, lv_color_hex(COLOR_REALTIME), 0);
    }
}

static void on_door_clicked(lv_event_t *e)
{
    door_open();
}

static void save_u8(const char *key, uint8_t value)
{
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, key, value);
        nvs_commit(h);
        nvs_close(h);
    }
}

/**
 * Slash over an icon that has no "-off" glyph (mdi:alarm-bell), built like MDI's own "-off"
 * slash (measured on mdi:bell-off, in units of the 24-unit icon grid): from (1.75, 2.36) to
 * (21.5, 22.1), 1.8 units wide with square ends; on its lower left it touches the glyph, on its
 * upper right a 1.65-unit gap in the background colour. Active while LV_OBJ_FLAG_USER_1 is set.
 */
static void icon_strike_cb(lv_event_t *e)
{
    lv_obj_t *icon = lv_event_get_target(e);
    if (!lv_obj_has_flag(icon, LV_OBJ_FLAG_USER_1)) {
        return;
    }
    lv_area_t a;
    lv_obj_get_coords(icon, &a);
    const int32_t px = BELL_ICON_PX;              // icon grid: 24 units = font size
    const int32_t cx = (a.x1 + a.x2 + 1) / 2 + px * STRIKE_DX / 1000;
    const int32_t cy = (a.y1 + a.y2 + 1) / 2 + px * STRIKE_DY / 1000;
    const int32_t half = px * 100 / 240;          // 10 units each way along x and y
    // Background band from the slash's centre line to the far edge of the gap (0.9 + 1.65
    // units wide), its centre 1.275 units up-right of the slash: per axis 1.275 / sqrt(2).
    const int32_t off = (px * 37566 + 500000) / 1000000;
    // Raw lv_draw_line() skips the recolor LVGL gives everything inside a pressed button (the
    // theme darkens it with "recolor"): apply it here, so slash and gap match glyph and button.
    const lv_color32_t rc = lv_obj_get_style_recolor_recursive(icon, LV_PART_MAIN);
    const lv_color_t rcol = lv_color_make(rc.red, rc.green, rc.blue);
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    // The gap: background colour from the slash's centre line outwards (the slash covers the rest).
    d.p1.x = cx - half + off;
    d.p1.y = cy - half - off;
    d.p2.x = cx + half + off;
    d.p2.y = cy + half - off;
    d.width = (px * 255 + 1200) / 2400;           // 0.9 + 1.65 units
    d.color = lv_color_mix(rcol, lv_obj_get_style_bg_color(lv_obj_get_parent(icon), 0), rc.alpha);
    lv_draw_line(lv_event_get_layer(e), &d);
    d.p1.x = cx - half;
    d.p1.y = cy - half;
    d.p2.x = cx + half;
    d.p2.y = cy + half;
    d.width = (px * 18 + 120) / 240;              // 1.8 units
    d.color = lv_color_mix(rcol, lv_obj_get_style_text_color(icon, 0), rc.alpha);
    lv_draw_line(lv_event_get_layer(e), &d);
}

static lv_obj_t *bell_icon(lv_obj_t *parent, const char *glyph)
{
    lv_obj_t *icon = text_label(parent, s_mdi_bell, COLOR_TEXT, glyph);
    lv_obj_add_event_cb(icon, icon_strike_cb, LV_EVENT_DRAW_POST, NULL);
    return icon;
}

/** Muted icons are dimmed with a solid mixed colour, not with opacity: the drawn slash has to
 *  cover the glyph under it (a see-through slash would show the glyph twice). */
static void icon_dim(lv_obj_t *icon, bool on)
{
    const lv_color_t text = lv_color_hex(COLOR_TEXT);
    const lv_color_t bg = lv_obj_get_style_bg_color(lv_obj_get_parent(icon), 0);
    lv_obj_set_style_text_color(icon, on ? text : lv_color_mix(text, bg, LV_OPA_60), 0);
}

static void buzzer_icon_show(lv_obj_t *icon, bool on)
{
    if (icon == NULL) {
        return;
    }
    lv_obj_set_flag(icon, LV_OBJ_FLAG_USER_1, !on);
    icon_dim(icon, on);
    lv_obj_invalidate(icon);
}

static void doorbell_icon_show(lv_obj_t *icon, bool on)
{
    if (icon == NULL) {
        return;
    }
    lv_label_set_text(icon, on ? s_glyph_bell : s_glyph_bell_off);
    icon_dim(icon, on);
}

static void button_show(lv_obj_t *btn, bool on)
{
    if (btn) {
        lv_obj_set_style_bg_color(btn, lv_color_hex(on ? COLOR_ACCENT : COLOR_ERROR), 0);
    }
}

/** Button and popup after a change: icons (crossed out and dimmed while muted) and colours
 *  (blue = rings, red = muted; the main button is blue while either one rings). */
static void bell_refresh(void)
{
    const bool any = s_buzzer_on || s_doorbell_on;
    button_show(s_bell_btn, any);
    button_show(s_pop_buzzer_btn, s_buzzer_on);
    button_show(s_pop_doorbell_btn, s_doorbell_on);
    buzzer_icon_show(s_buzzer_icon, s_buzzer_on);
    buzzer_icon_show(s_pop_buzzer_icon, s_buzzer_on);
    doorbell_icon_show(s_doorbell_icon, s_doorbell_on);
    doorbell_icon_show(s_pop_doorbell_icon, s_doorbell_on);
    ha_mqtt_report_bell(any);
}

static void buzzer_set(bool on, bool save)
{
    s_buzzer_on = on;
    fermax_io_set_buzzer_mute(!on);  // fermax_io picks the level for the relay type
    ha_mqtt_report_buzzer(on);
    if (save) {
        save_u8("bell", on);  // key from when there was only the buzzer
    }
    bell_refresh();
}

static void doorbell_set(bool on, bool save)
{
    s_doorbell_on = on;
    ha_mqtt_report_doorbell(on);
    if (save) {
        save_u8("doorbell", on);
    }
    bell_refresh();
}

/** The bell button and the "Klingel" switch in Home Assistant: both at once. */
static void bell_set_all(bool on)
{
    buzzer_set(on, true);
    doorbell_set(on, true);
}

static void on_bell_clicked(lv_event_t *e)
{
    bell_set_all(!(s_buzzer_on || s_doorbell_on));  // anything on: mute all, else all on
}

static void bell_popup_close(void)
{
    if (s_bell_popup) {
        lv_obj_delete(s_bell_popup);
        s_bell_popup = NULL;
        s_pop_buzzer_btn = s_pop_doorbell_btn = s_pop_buzzer_icon = s_pop_doorbell_icon = NULL;
    }
}

static void on_bell_popup_close(lv_event_t *e)
{
    bell_popup_close();
}

static void on_pop_buzzer(lv_event_t *e)
{
    buzzer_set(!s_buzzer_on, true);
}

static void on_pop_doorbell(lv_event_t *e)
{
    doorbell_set(!s_doorbell_on, true);
}

static void on_bell_long_pressed(lv_event_t *e)
{
    bell_popup_close();
    s_bell_popup = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_bell_popup, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_bell_popup, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_bell_popup, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_bell_popup, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_bell_popup, 0, 0);
    lv_obj_set_style_radius(s_bell_popup, 0, 0);
    lv_obj_set_style_pad_all(s_bell_popup, 0, 0);
    lv_obj_add_event_cb(s_bell_popup, on_bell_popup_close, LV_EVENT_CLICKED, NULL);  // tap outside: close

    // Same size and place as the door + bell row, just above it: buzzer left, doorbell right.
    lv_obj_t *row = plain_container(s_bell_popup);
    lv_obj_set_size(row, 720 - 2 * 16, 140);
    lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, -76 - 140 - 14);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 14, 0);
    s_pop_buzzer_btn = control_button(row, COLOR_ACCENT, on_pop_buzzer);
    s_pop_buzzer_icon = bell_icon(s_pop_buzzer_btn, s_glyph_buzzer);
    lv_obj_center(s_pop_buzzer_icon);
    s_pop_doorbell_btn = control_button(row, COLOR_ACCENT, on_pop_doorbell);
    s_pop_doorbell_icon = bell_icon(s_pop_doorbell_btn, s_glyph_bell);
    lv_obj_center(s_pop_doorbell_icon);
    bell_refresh();
}

static lv_obj_t *control_button(lv_obj_t *parent, uint32_t bg, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, lv_pct(100));
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_style_radius(b, 18, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    }
    return b;
}

static lv_obj_t *icon_button(lv_obj_t *parent, uint32_t bg, const lv_image_dsc_t *img, lv_event_cb_t cb)
{
    lv_obj_t *b = control_button(parent, bg, cb);
    lv_obj_t *i = lv_image_create(b);
    lv_image_set_src(i, img);
    lv_obj_center(i);
    return b;
}

// --------------------------------------------------------------------------
// Three configurable square buttons: each fires a Home Assistant device trigger. Label and
// icon are set from Home Assistant (text entities) and saved in NVS. Icon + label: icon on
// top; icon only: a bigger icon; label only: just the text.
// Optional on/off state per button, also set from Home Assistant: blue = on, red with a dimmed
// icon (or the second icon) = off, like the bell button. Without a state the tile stays neutral.
// --------------------------------------------------------------------------

#define HA_TILE       220  // square tiles: 3 x 220 + 2 x 14 = 688 px (screen width minus margins)
#define HA_ICON_SMALL 96   // icon above a label
#define HA_ICON_BIG   150  // icon without label

static lv_obj_t *s_ha_btn[HA_BUTTON_COUNT];
static lv_obj_t *s_ha_icon[HA_BUTTON_COUNT];
static lv_obj_t *s_ha_lbl[HA_BUTTON_COUNT];
static int64_t s_ha_flash_until[HA_BUTTON_COUNT];
static char s_ha_text[HA_BUTTON_COUNT][HA_LABEL_MAX + 1];
static uint32_t s_ha_cp[HA_BUTTON_COUNT];  // icon code point, 0 = none
static uint32_t s_ha_cp_off[HA_BUTTON_COUNT];  // icon while the state is off, 0 = same icon
static ha_button_state_t s_ha_state[HA_BUTTON_COUNT];
static const lv_font_t *s_mdi_small;
static const lv_font_t *s_mdi_big;

static void utf8_encode(uint32_t cp, char out[5])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        out[1] = 0;
    } else if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        out[2] = 0;
    } else if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        out[3] = 0;
    } else {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        out[4] = 0;
    }
}

static void ha_tile_refresh(int i)
{
    const bool has_state = s_ha_state[i] != HA_BUTTON_STATE_NONE;
    const bool on = s_ha_state[i] == HA_BUTTON_STATE_ON;
    const uint32_t cp = ha_button_icon(s_ha_state[i], s_ha_cp[i], s_ha_cp_off[i]);
    const bool has_icon = cp != 0;
    const bool has_text = s_ha_text[i][0] != '\0';

    if (s_ha_flash_until[i] == 0) {  // else ha_cmd_timer_cb refreshes the tile after the flash
        if (has_state) {
            button_show(s_ha_btn[i], on);
        } else {
            lv_obj_set_style_bg_color(s_ha_btn[i], lv_color_hex(COLOR_ROW), 0);
        }
    }
    icon_dim(s_ha_icon[i], !has_state || on);

    if (has_icon) {
        char glyph[5];
        utf8_encode(cp, glyph);
        lv_obj_set_style_text_font(s_ha_icon[i], has_text ? s_mdi_small : s_mdi_big, 0);
        lv_label_set_text(s_ha_icon[i], glyph);
        lv_obj_remove_flag(s_ha_icon[i], LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ha_icon[i], LV_OBJ_FLAG_HIDDEN);
    }

    if (has_text || !has_icon) {
        char fallback[12];
        snprintf(fallback, sizeof(fallback), "Taste %d", i + 1);
        lv_label_set_text(s_ha_lbl[i], has_text ? s_ha_text[i] : fallback);
        lv_obj_set_style_text_color(s_ha_lbl[i], lv_color_hex(has_text || has_state ? COLOR_TEXT : COLOR_MUTED), 0);
        // Label only: the bigger row font; under an icon: the body font, up to two lines.
        lv_obj_set_style_text_font(s_ha_lbl[i], has_icon ? g_ui_font.body : g_ui_font.label, 0);
        lv_obj_remove_flag(s_ha_lbl[i], LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ha_lbl[i], LV_OBJ_FLAG_HIDDEN);
    }
}

static void nvs_save_str(const char *key, const char *value)
{
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, key, value);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void ha_label_set(int i, const char *text, bool save)
{
    strlcpy(s_ha_text[i], text, sizeof(s_ha_text[i]));
    ha_tile_refresh(i);
    if (save) {
        char key[8];
        snprintf(key, sizeof(key), "lbl%d", i + 1);
        nvs_save_str(key, text);
    }
    ha_mqtt_report_label(i, text);
}

static uint32_t ha_icon_codepoint(int i, const char *icon)
{
    uint32_t cp = 0;
    if (icon[0]) {
        cp = mdi_codepoint(icon);
        if (cp == 0) {
            ESP_LOGW("ui", "unknown icon \"%s\" for button %d", icon, i + 1);
            cp = mdi_codepoint("mdi:help-circle-outline");  // visible hint: the name is wrong
        }
    }
    return cp;
}

static void ha_icon_set(int i, const char *icon, bool save)
{
    s_ha_cp[i] = ha_icon_codepoint(i, icon);
    ha_tile_refresh(i);
    if (save) {
        char key[8];
        snprintf(key, sizeof(key), "ico%d", i + 1);
        nvs_save_str(key, icon);
    }
    ha_mqtt_report_icon(i, icon);
}

static void ha_icon_off_set(int i, const char *icon, bool save)
{
    s_ha_cp_off[i] = ha_icon_codepoint(i, icon);
    ha_tile_refresh(i);
    if (save) {
        char key[8];
        snprintf(key, sizeof(key), "icoff%d", i + 1);
        nvs_save_str(key, icon);
    }
    ha_mqtt_report_icon_off(i, icon);
}

static void ha_state_set(int i, ha_button_state_t state, bool save)
{
    const bool changed = state != s_ha_state[i];
    s_ha_state[i] = state;
    ha_tile_refresh(i);
    if (save && changed) {  // may be set often: no flash write without a change
        char key[8];
        snprintf(key, sizeof(key), "state%d", i + 1);
        save_u8(key, (uint8_t)state);
    }
    ha_mqtt_report_button_state(i, state);
}

static void on_ha_button(lv_event_t *e)
{
    const int i = (int)(uintptr_t)lv_event_get_user_data(e);
    const bool ok = ha_mqtt_state() == HA_STATE_CONNECTED;
    ha_mqtt_button_pressed(i);
    // Feedback: green = sent to Home Assistant, red = not connected (neutral on a tile that is
    // already red because its state is off).
    const uint32_t failed = s_ha_state[i] == HA_BUTTON_STATE_OFF ? COLOR_ROW : COLOR_ERROR;
    lv_obj_set_style_bg_color(s_ha_btn[i], lv_color_hex(ok ? COLOR_REALTIME : failed), 0);
    s_ha_flash_until[i] = now_ms() + 600;
}

static const lv_font_t *mdi_font(int px)
{
    lv_font_t *f = lv_tiny_ttf_create_data_ex(mdi_ttf_start, (size_t)(mdi_ttf_end - mdi_ttf_start), px,
                                              LV_FONT_KERNING_NONE, 16);  // single icons: small cache
    return f ? f : g_ui_font.title;
}

static void build_ha_buttons(lv_obj_t *scr)
{
    s_mdi_small = mdi_font(HA_ICON_SMALL);
    s_mdi_big = mdi_font(HA_ICON_BIG);

    lv_obj_t *bar = plain_container(scr);
    lv_obj_set_size(bar, 720 - 2 * 16, HA_TILE);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -76 - 140 - 14);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    nvs_handle_t h = 0;
    if (nvs_open("ui", NVS_READONLY, &h) != ESP_OK) {
        h = 0;
    }
    for (int i = 0; i < HA_BUTTON_COUNT; i++) {
        lv_obj_t *b = lv_button_create(bar);
        lv_obj_set_size(b, HA_TILE, HA_TILE);
        lv_obj_set_style_radius(b, 18, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(COLOR_ROW), 0);
        lv_obj_set_style_pad_all(b, 12, 0);
        lv_obj_set_style_pad_row(b, 4, 0);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_event_cb(b, on_ha_button, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        s_ha_btn[i] = b;

        s_ha_icon[i] = text_label(b, s_mdi_small, COLOR_TEXT, "");
        s_ha_lbl[i] = text_label(b, g_ui_font.body, COLOR_TEXT, "");
        lv_obj_set_width(s_ha_lbl[i], lv_pct(100));
        lv_obj_set_style_text_align(s_ha_lbl[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_max_height(s_ha_lbl[i], 2 * lv_font_get_line_height(g_ui_font.label), 0);
        lv_label_set_long_mode(s_ha_lbl[i], LV_LABEL_LONG_MODE_WRAP);

        char key[8];
        char text[HA_LABEL_MAX + 1];
        size_t len = sizeof(text);
        snprintf(key, sizeof(key), "lbl%d", i + 1);
        if (h == 0 || nvs_get_str(h, key, text, &len) != ESP_OK) {
            snprintf(text, sizeof(text), "Taste %d", i + 1);  // never set: placeholder
        }
        ha_label_set(i, text, false);

        char icon[HA_ICON_MAX + 1];
        len = sizeof(icon);
        snprintf(key, sizeof(key), "ico%d", i + 1);
        if (h == 0 || nvs_get_str(h, key, icon, &len) != ESP_OK) {
            icon[0] = '\0';
        }
        ha_icon_set(i, icon, false);

        len = sizeof(icon);
        snprintf(key, sizeof(key), "icoff%d", i + 1);
        if (h == 0 || nvs_get_str(h, key, icon, &len) != ESP_OK) {
            icon[0] = '\0';
        }
        ha_icon_off_set(i, icon, false);

        uint8_t state = HA_BUTTON_STATE_NONE;
        snprintf(key, sizeof(key), "state%d", i + 1);
        if (h) {
            nvs_get_u8(h, key, &state);
        }
        ha_state_set(i, state <= HA_BUTTON_STATE_ON ? (ha_button_state_t)state : HA_BUTTON_STATE_NONE, false);
    }
    if (h) {
        nvs_close(h);
    }
}

// Commands from Home Assistant arrive on the MQTT task. They are queued and applied here in
// the LVGL task: taking the display lock from the MQTT task could deadlock against the LVGL
// task publishing a state report through the MQTT client.
typedef enum { HA_CMD_DOOR, HA_CMD_BELL, HA_CMD_BUZZER, HA_CMD_DOORBELL, HA_CMD_BRIGHTNESS, HA_CMD_AUTO, HA_CMD_LABEL, HA_CMD_ICON,
               HA_CMD_ICON_OFF, HA_CMD_STATE } ha_cmd_type_t;
typedef struct {
    ha_cmd_type_t type;
    int value;
    char text[HA_ICON_MAX + 1];  // label, icon name or state payload
} ha_cmd_t;

static QueueHandle_t s_ha_q;

static void ha_queue(ha_cmd_type_t type, int value, const char *text)
{
    ha_cmd_t c = { .type = type, .value = value };
    if (text) {
        strlcpy(c.text, text, sizeof(c.text));
    }
    if (s_ha_q) {
        xQueueSend(s_ha_q, &c, 0);
    }
}

static void cb_door(void) { ha_queue(HA_CMD_DOOR, 0, NULL); }
static void cb_bell(bool on) { ha_queue(HA_CMD_BELL, on, NULL); }
static void cb_buzzer(bool on) { ha_queue(HA_CMD_BUZZER, on, NULL); }
static void cb_doorbell(bool on) { ha_queue(HA_CMD_DOORBELL, on, NULL); }
static void cb_brightness(int pct) { ha_queue(HA_CMD_BRIGHTNESS, pct, NULL); }
static void cb_auto(bool on) { ha_queue(HA_CMD_AUTO, on, NULL); }
static void cb_label(int i, const char *text) { ha_queue(HA_CMD_LABEL, i, text); }
static void cb_icon(int i, const char *icon) { ha_queue(HA_CMD_ICON, i, icon); }
static void cb_icon_off(int i, const char *icon) { ha_queue(HA_CMD_ICON_OFF, i, icon); }
static void cb_state(int i, ha_button_state_t state) { ha_queue(HA_CMD_STATE, i, ha_button_state_payload(state)); }

static const ha_callbacks_t s_ha_callbacks = {
    .door_open = cb_door,
    .bell_set = cb_bell,
    .buzzer_set = cb_buzzer,
    .doorbell_set = cb_doorbell,
    .brightness_set = cb_brightness,
    .auto_brightness_set = cb_auto,
    .label_set = cb_label,
    .icon_set = cb_icon,
    .icon_off_set = cb_icon_off,
    .state_set = cb_state,
};

const ha_callbacks_t *ui_ha_callbacks(void)
{
    return &s_ha_callbacks;
}

static void ha_cmd_timer_cb(lv_timer_t *t)
{
    ha_cmd_t c;
    while (s_ha_q && xQueueReceive(s_ha_q, &c, 0) == pdTRUE) {
        switch (c.type) {
        case HA_CMD_DOOR:
            door_open();
            break;
        case HA_CMD_BELL:
            bell_set_all(c.value != 0);
            break;
        case HA_CMD_BUZZER:
            buzzer_set(c.value != 0, true);
            break;
        case HA_CMD_DOORBELL:
            doorbell_set(c.value != 0, true);
            break;
        case HA_CMD_BRIGHTNESS:
            ui_brightness_set_manual(c.value);
            break;
        case HA_CMD_AUTO:
            ui_brightness_set_auto(c.value != 0);
            break;
        case HA_CMD_LABEL:
            if (c.value >= 0 && c.value < HA_BUTTON_COUNT) {
                c.text[HA_LABEL_MAX] = '\0';
                ha_label_set(c.value, c.text, true);
            }
            break;
        case HA_CMD_ICON:
            if (c.value >= 0 && c.value < HA_BUTTON_COUNT) {
                ha_icon_set(c.value, c.text, true);
            }
            break;
        case HA_CMD_ICON_OFF:
            if (c.value >= 0 && c.value < HA_BUTTON_COUNT) {
                ha_icon_off_set(c.value, c.text, true);
            }
            break;
        case HA_CMD_STATE:
            if (c.value >= 0 && c.value < HA_BUTTON_COUNT) {
                ha_state_set(c.value, ha_button_state_parse(c.text), true);
            }
            break;
        }
    }
    for (int i = 0; i < HA_BUTTON_COUNT; i++) {
        if (s_ha_flash_until[i] && now_ms() >= s_ha_flash_until[i]) {
            s_ha_flash_until[i] = 0;
            ha_tile_refresh(i);
        }
    }
}

static void build_controls(lv_obj_t *scr)
{
    lv_obj_t *bar = plain_container(scr);
    lv_obj_set_size(bar, 720 - 2 * 16, 140);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -76);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(bar, 14, 0);

    // Door opener: a single tap sends one opener pulse (length and hard cap in fermax_io).
    s_door_btn = icon_button(bar, COLOR_ACCENT, &img_door_64, on_door_clicked);
    // Bell button: buzzer icon + bell icon. Tap: mute both / both on; hold: one button each.
    utf8_encode(mdi_codepoint("mdi:alarm-bell"), s_glyph_buzzer);
    utf8_encode(mdi_codepoint("mdi:bell"), s_glyph_bell);
    utf8_encode(mdi_codepoint("mdi:bell-off"), s_glyph_bell_off);
    s_mdi_bell = mdi_font(BELL_ICON_PX);
    s_bell_btn = control_button(bar, COLOR_ACCENT, NULL);
    // SHORT_CLICKED, not CLICKED: CLICKED also follows a long press.
    lv_obj_add_event_cb(s_bell_btn, on_bell_clicked, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(s_bell_btn, on_bell_long_pressed, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_set_flex_flow(s_bell_btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_bell_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_bell_btn, 24, 0);
    s_buzzer_icon = bell_icon(s_bell_btn, s_glyph_buzzer);
    s_doorbell_icon = bell_icon(s_bell_btn, s_glyph_bell);

    // Restore the last settings (default: both on).
    uint8_t buzzer = 1, doorbell = 1;
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "bell", &buzzer);
        nvs_get_u8(h, "doorbell", &doorbell);
        nvs_close(h);
    }
    s_doorbell_on = doorbell != 0;
    ha_mqtt_report_doorbell(s_doorbell_on);
    buzzer_set(buzzer != 0, false);
}

static void controls_update(void)
{
    if (s_door_open_until && now_ms() >= s_door_open_until) {
        s_door_open_until = 0;
        lv_obj_set_style_bg_color(s_door_btn, lv_color_hex(COLOR_ACCENT), 0);
    }
}

static void on_header_long_pressed(lv_event_t *e)
{
    overview_close();  // it sits on the top layer and would cover the settings screen
    ui_settings_open();
}

static void on_header_short_clicked(lv_event_t *e)
{
    overview_close();  // a tap on the clock leaves the detail view too
}

void ui_init(void)
{
    bsp_display_lock(-1);

    g_ui_font.clock = ttf(64);
    g_ui_font.date = ttf(30);
    g_ui_font.badge = ttf(44);
    g_ui_font.label = ttf(34);
    g_ui_font.minutes = ttf(48);
    g_ui_font.small = ttf(24);
    g_ui_font.title = ttf(40);
    g_ui_font.body = ttf(30);

    ui_brightness_init();

    s_snapshot = heap_caps_calloc(MAX_ROWS, sizeof(*s_snapshot), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    assert(s_snapshot != NULL);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(COLOR_TEXT), 0);

    // Header: "19:21  Samstag, 28. November 2026" in one line.
    // Press and hold it to open the settings.
    lv_obj_t *header = lv_obj_create(scr);
    lv_obj_remove_flag(header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(header, 720 - 2 * 16, 96);
    lv_obj_align(header, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(header, lv_color_hex(COLOR_ROW_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(header, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_radius(header, 18, 0);
    lv_obj_set_style_pad_hor(header, 16, 0);
    lv_obj_set_style_pad_ver(header, 0, 0);
    lv_obj_set_style_pad_column(header, 24, 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_event_cb(header, on_header_long_pressed, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(header, on_header_short_clicked, LV_EVENT_SHORT_CLICKED, NULL);

    s_time = text_label(header, g_ui_font.clock, COLOR_TEXT, "--:--");
    s_date = text_label(header, g_ui_font.date, COLOR_MUTED, "");
    lv_obj_set_flex_grow(s_date, 1);
    lv_label_set_long_mode(s_date, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_translate_y(s_date, 6, 0);  // align the date's baseline with the clock

    lv_obj_t *title = text_label(scr, g_ui_font.small, COLOR_MUTED, "PRATERSTERN");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 32, 140);

    lv_obj_t *list = plain_container(scr);
    lv_obj_set_size(list, 720 - 2 * 16, LV_SIZE_CONTENT);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 180);
    lv_obj_set_style_pad_row(list, 14, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);  // rows inside are the click targets

    s_row_count = g_board_row_count < MAX_ROWS ? g_board_row_count : MAX_ROWS;
    for (size_t i = 0; i < s_row_count; i++) {
        build_row(list, i);
    }

    build_controls(scr);
    build_ha_buttons(scr);
    s_ha_q = xQueueCreate(16, sizeof(ha_cmd_t));  // a scene may set all four values of all buttons
    lv_timer_create(ha_cmd_timer_cb, 100, NULL);

    s_status = text_label(scr, g_ui_font.small, COLOR_MUTED, "");
    lv_obj_set_width(s_status, 720 - 64);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_status, LV_ALIGN_BOTTOM_LEFT, 32, -28);

    refresh_cb(NULL);
    s_refresh_timer = lv_timer_create(refresh_cb, 1000, NULL);

    bsp_display_unlock();
}
