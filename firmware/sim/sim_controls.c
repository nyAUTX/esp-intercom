// Control window of the simulator: switches for the firmware's mock data and for the
// simulated board state (data sources offline, Wi-Fi, Home Assistant, light sensor).
// LVGL on a second SDL window; the firmware UI stays on the default display.
#include <stdio.h>
#include <SDL2/SDL.h>
#include "lvgl.h"
#include "esp_log.h"
#include "sim.h"

#define CTRL_W 380
#define CTRL_H 760
#define C_BG     0x14181d
#define C_PANEL  0x1f252d
#define C_TEXT   0xf2f2f2
#define C_MUTED  0x8a939c
#define C_ACCENT 0x2f7de1

extern const uint8_t font_ttf_start[] asm("_binary_Montserrat_Medium_ttf_start");
extern const uint8_t font_ttf_end[] asm("_binary_Montserrat_Medium_ttf_end");

static const char *TAG = "controls";
static lv_display_t *s_disp;
static SDL_Window *s_win;
static lv_font_t *s_font, *s_font_small;
static lv_obj_t *s_lux_label;

static lv_obj_t *section(lv_obj_t *parent, const char *title, const char *note)
{
    lv_obj_t *t = lv_label_create(parent);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_color(t, lv_color_hex(C_ACCENT), 0);
    lv_obj_set_style_pad_top(t, 6, 0);

    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_set_size(p, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(p, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_radius(p, 10, 0);
    lv_obj_set_style_pad_all(p, 10, 0);
    lv_obj_set_style_pad_row(p, 8, 0);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    if (note) {
        lv_obj_t *n = lv_label_create(p);
        lv_label_set_text(n, note);
        lv_obj_set_width(n, lv_pct(100));
        lv_label_set_long_mode(n, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(n, s_font_small, 0);
        lv_obj_set_style_text_color(n, lv_color_hex(C_MUTED), 0);
    }
    return p;
}

typedef struct {
    volatile bool *flag;
    bool           invert;  // switch on = flag false
    const char    *name;
} toggle_t;

static void on_toggle(lv_event_t *e)
{
    const toggle_t *t = lv_event_get_user_data(e);
    const bool on = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    *t->flag = t->invert ? !on : on;
    ESP_LOGI(TAG, "%s: %s", t->name, on ? "on" : "off");
}

static void toggle(lv_obj_t *panel, const char *text, volatile bool *flag, bool invert)
{
    toggle_t *t = lv_malloc(sizeof(*t));
    *t = (toggle_t){ flag, invert, text };

    lv_obj_t *row = lv_obj_create(panel);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *l = lv_label_create(row);
    lv_label_set_text(l, text);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_flex_grow(l, 1);

    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, 50, 26);
    if (invert ? !*flag : *flag) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(sw, on_toggle, LV_EVENT_VALUE_CHANGED, t);
}

static void on_wifi(lv_event_t *e)
{
    static const net_state_t states[] = { NET_STATE_CONNECTED, NET_STATE_CONNECTING, NET_STATE_UNCONFIGURED };
    const uint32_t i = lv_dropdown_get_selected(lv_event_get_target_obj(e));
    g_sim.wifi = states[i < 3 ? i : 0];
    ESP_LOGI(TAG, "Wi-Fi: %s", i == 0 ? "connected" : i == 1 ? "connecting" : "not set up");
}

static void on_lux(lv_event_t *e)
{
    g_sim.lux = (float)lv_slider_get_value(lv_event_get_target_obj(e));
    lv_label_set_text_fmt(s_lux_label, "Light sensor: %d lx", (int)g_sim.lux);
}

static void build(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(C_TEXT), 0);
    lv_obj_set_style_text_font(scr, s_font, 0);
    lv_obj_set_style_pad_all(scr, 12, 0);
    lv_obj_set_style_pad_row(scr, 6, 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);

    lv_obj_t *p = section(scr, "Mock data", "The firmware's CONFIG_TRANSIT_MOCK_DISRUPTIONS, each on its own. "
                                            "Applies with the next update: Wiener Linien every 15 s, ÖBB every 40 s.");
    toggle(p, "U2 disruption (triangle, banner)", &g_sim.mock[SIM_MOCK_WL_ALERT], false);
    toggle(p, "O to Bruno-Marek-Allee: only one departure, in 60 min", &g_sim.mock[SIM_MOCK_SINGLE_DEP], false);
    toggle(p, "S-Bahn: 2nd train cancelled", &g_sim.mock[SIM_MOCK_CANCEL], false);
    toggle(p, "S-Bahn: 3rd train 4 min late", &g_sim.mock[SIM_MOCK_DELAY], false);

    p = section(scr, "Data sources", "Offline: requests fail. The status line appears after 2 (WL) or 4 (ÖBB) "
                                     "minutes, rows are greyed out after 5.");
    toggle(p, "Wiener Linien online", &g_sim.wl_offline, true);
    toggle(p, "ÖBB online", &g_sim.oebb_offline, true);

    p = section(scr, "Board", NULL);
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, "Wi-Fi");
    lv_obj_t *dd = lv_dropdown_create(p);
    lv_obj_set_width(dd, lv_pct(100));
    lv_dropdown_set_options(dd, "connected\nconnecting\nnot set up");
    lv_obj_set_style_text_font(dd, &lv_font_montserrat_16, 0);  // has the arrow symbol (TTF hasn't)
    lv_dropdown_set_selected(dd, g_sim.wifi == NET_STATE_CONNECTED ? 0 : g_sim.wifi == NET_STATE_CONNECTING ? 1 : 2);
    lv_obj_add_event_cb(dd, on_wifi, LV_EVENT_VALUE_CHANGED, NULL);
    toggle(p, "Home Assistant connected", &g_sim.ha_connected, false);

    if (g_sim.lux >= 0) {
        s_lux_label = lv_label_create(p);
        lv_obj_t *s = lv_slider_create(p);
        lv_obj_set_width(s, lv_pct(95));
        lv_obj_align(s, LV_ALIGN_CENTER, 0, 0);
        lv_slider_set_range(s, 0, 1000);
        lv_slider_set_value(s, (int32_t)g_sim.lux, LV_ANIM_OFF);
        lv_obj_add_event_cb(s, on_lux, LV_EVENT_VALUE_CHANGED, NULL);
        lv_label_set_text_fmt(s_lux_label, "Light sensor: %d lx", (int)g_sim.lux);
    }

    l = lv_label_create(scr);
    lv_label_set_text(l, "Closing this window hides it; F2 in the simulator window brings it back.");
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(l, s_font_small, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(C_MUTED), 0);
}

void sim_controls_create(int main_x, int main_y, int main_w, int main_h)
{
    lv_display_t *main_disp = lv_display_get_default();
    SDL_Window *main_win = lv_sdl_window_get_window(main_disp);
    SDL_Rect r = { 0, 0, 1920, 1080 };
    SDL_GetDisplayUsableBounds(main_win ? SDL_GetWindowDisplayIndex(main_win) : 0, &r);
    const int h = CTRL_H < main_h ? CTRL_H : main_h;  // the window size is fixed: no LVGL resize

    s_disp = lv_sdl_window_create(CTRL_W, h);
    if (s_disp == NULL) {
        ESP_LOGE(TAG, "could not open the control window");
        return;
    }
    s_win = lv_sdl_window_get_window(s_disp);
    lv_sdl_window_set_title(s_disp, "esp-intercom simulator: controls");

    // Right of the simulator window, or left of it if there is no room; same top.
    int x = main_x + main_w + 12;
    if (x + CTRL_W > r.x + r.w) {
        x = main_x - CTRL_W - 12 < r.x ? r.x + r.w - CTRL_W : main_x - CTRL_W - 12;
    }
    SDL_SetWindowPosition(s_win, x, main_y);

    // The window's mouse and screen belong to this display; the UI keeps the default one.
    lv_display_set_default(s_disp);
    lv_sdl_mouse_create();
    s_font = lv_tiny_ttf_create_data(font_ttf_start, (size_t)(font_ttf_end - font_ttf_start), 17);
    s_font_small = lv_tiny_ttf_create_data(font_ttf_start, (size_t)(font_ttf_end - font_ttf_start), 14);
    lv_display_set_theme(s_disp, lv_theme_default_init(s_disp, lv_color_hex(C_ACCENT), lv_color_hex(0xe5534b),
                                                       true, s_font));
    build(lv_display_get_screen_active(s_disp));
    lv_display_set_default(main_disp);
}

void sim_controls_toggle(void)
{
    if (s_win == NULL) {
        return;
    }
    if (SDL_GetWindowFlags(s_win) & SDL_WINDOW_HIDDEN) {
        SDL_ShowWindow(s_win);
        SDL_RaiseWindow(s_win);
    } else {
        SDL_HideWindow(s_win);
    }
}

bool sim_controls_is_window(uint32_t window_id)
{
    return s_win && SDL_GetWindowID(s_win) == window_id;
}

lv_display_t *sim_controls_display(void)
{
    return s_disp;
}
