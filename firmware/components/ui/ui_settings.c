// Settings screen: Wi-Fi setup (scan, pick a network, enter the password) and
// data source information. Everything here runs in the LVGL task; the Wi-Fi
// scan runs in its own task inside the net component and is polled.

#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "lwip/ip4_addr.h"
#include "net.h"
#include "ui_internal.h"
#include "esp_timer.h"
#include "bsp/display.h"
#include "nvs.h"

static lv_obj_t *s_scr;
static lv_obj_t *s_home;
static lv_obj_t *s_wifi_status;
static lv_obj_t *s_scan_btn;
static lv_obj_t *s_scan_info;
static lv_obj_t *s_spinner;
static lv_obj_t *s_list;
static lv_timer_t *s_timer;
static net_scan_state_t s_shown_scan_state = NET_SCAN_IDLE;

// Password dialog
static lv_obj_t *s_dialog;
static lv_obj_t *s_ta_ssid;
static lv_obj_t *s_ta_pass;
static lv_obj_t *s_dialog_err;
static lv_obj_t *s_kb;

// --------------------------------------------------------------------------
// Small widget helpers
// --------------------------------------------------------------------------

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, uint32_t bg, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, 84);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_radius(b, 16, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 28, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = label(b, g_ui_font.body, COLOR_TEXT, text);
    lv_obj_center(l);
    return b;
}

static lv_obj_t *card(lv_obj_t *parent)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_width(c, lv_pct(100));
    lv_obj_set_height(c, LV_SIZE_CONTENT);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(c, lv_color_hex(COLOR_ROW), 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_radius(c, 18, 0);
    lv_obj_set_style_pad_all(c, 24, 0);
    lv_obj_set_style_pad_row(c, 16, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    return c;
}

static const char *signal_text(int rssi)
{
    if (rssi >= -60) {
        return "Signal sehr gut";
    }
    if (rssi >= -70) {
        return "Signal gut";
    }
    if (rssi >= -80) {
        return "Signal schwach";
    }
    return "Signal sehr schwach";
}

// --------------------------------------------------------------------------
// Password dialog
// --------------------------------------------------------------------------

static void dialog_close(void)
{
    if (s_dialog) {
        // Async: this can run inside an event of a widget that lives in the dialog.
        lv_obj_delete_async(s_dialog);  // also deletes the keyboard and text areas
        s_dialog = NULL;
        s_kb = s_ta_ssid = s_ta_pass = s_dialog_err = NULL;
    }
}

static void dialog_connect(void)
{
    const char *ssid = lv_textarea_get_text(s_ta_ssid);
    const char *pass = lv_textarea_get_text(s_ta_pass);
    const size_t plen = strlen(pass);

    if (ssid[0] == '\0') {
        lv_label_set_text(s_dialog_err, "Bitte einen Netzwerknamen eingeben.");
        return;
    }
    if (plen > 0 && plen < 8) {
        lv_label_set_text(s_dialog_err, "Das Passwort muss mindestens 8 Zeichen haben.");
        return;
    }
    const esp_err_t err = net_set_credentials(ssid, pass);
    if (err != ESP_OK) {
        lv_label_set_text_fmt(s_dialog_err, "Speichern fehlgeschlagen (%s).", esp_err_to_name(err));
        return;
    }
    dialog_close();
}

static void on_connect_clicked(lv_event_t *e)
{
    dialog_connect();
}

static void on_cancel_clicked(lv_event_t *e)
{
    dialog_close();
}

static void on_kb_event(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        dialog_connect();
    } else if (code == LV_EVENT_CANCEL) {
        dialog_close();
    }
}

static void on_ta_focused(lv_event_t *e)
{
    if (s_kb) {
        lv_keyboard_set_textarea(s_kb, lv_event_get_target_obj(e));
    }
}

static void on_show_pass_changed(lv_event_t *e)
{
    lv_obj_t *cb = lv_event_get_target_obj(e);
    lv_textarea_set_password_mode(s_ta_pass, !lv_obj_has_state(cb, LV_STATE_CHECKED));
}

static lv_obj_t *textarea(lv_obj_t *parent, const char *text, uint32_t max_len)
{
    lv_obj_t *ta = lv_textarea_create(parent);
    lv_obj_set_width(ta, lv_pct(100));
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, max_len);
    lv_obj_set_style_text_font(ta, g_ui_font.body, 0);
    lv_obj_set_style_bg_color(ta, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_text_color(ta, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_border_color(ta, lv_color_hex(COLOR_ACCENT), LV_STATE_FOCUSED);
    lv_textarea_set_text(ta, text);
    lv_obj_add_event_cb(ta, on_ta_focused, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(ta, on_ta_focused, LV_EVENT_CLICKED, NULL);
    return ta;
}

static void dialog_open(const char *ssid, bool secure)
{
    dialog_close();

    // Full-screen dimmed overlay on the top layer: it floats above the settings
    // screen (whose flex column layout would otherwise squeeze it in as a child)
    // and blocks touches to the list behind it.
    s_dialog = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_dialog, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_dialog, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_dialog, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_dialog, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_dialog, 0, 0);
    lv_obj_set_style_radius(s_dialog, 0, 0);
    lv_obj_set_style_pad_all(s_dialog, 0, 0);
    lv_obj_set_style_text_color(s_dialog, lv_color_hex(COLOR_TEXT), 0);  // top layer has no inherited colour

    lv_obj_t *panel = card(s_dialog);
    lv_obj_set_width(panel, 720 - 48);
    lv_obj_align(panel, LV_ALIGN_TOP_MID, 0, 40);

    label(panel, g_ui_font.title, COLOR_TEXT, "Mit WLAN verbinden");
    label(panel, g_ui_font.small, COLOR_MUTED, "Netzwerkname (SSID)");
    s_ta_ssid = textarea(panel, ssid, 32);
    label(panel, g_ui_font.small, COLOR_MUTED, secure ? "Passwort" : "Passwort (offenes Netz: leer lassen)");
    s_ta_pass = textarea(panel, "", 63);
    lv_textarea_set_password_mode(s_ta_pass, true);

    lv_obj_t *show = lv_checkbox_create(panel);
    lv_checkbox_set_text(show, "Passwort anzeigen");
    lv_obj_set_style_text_font(show, g_ui_font.small, 0);
    lv_obj_set_style_text_color(show, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_add_event_cb(show, on_show_pass_changed, LV_EVENT_VALUE_CHANGED, NULL);

    s_dialog_err = label(panel, g_ui_font.small, COLOR_ERROR, "");

    lv_obj_t *row = lv_obj_create(panel);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 16, 0);
    button(row, "Abbrechen", COLOR_ROW_PRESS, on_cancel_clicked);
    button(row, "Verbinden", COLOR_ACCENT, on_connect_clicked);

    // On-screen keyboard (built-in font: it has the key symbols).
    s_kb = lv_keyboard_create(s_dialog);
    lv_obj_set_size(s_kb, lv_pct(100), 460);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_text_font(s_kb, &lv_font_montserrat_24, 0);
    lv_obj_add_event_cb(s_kb, on_kb_event, LV_EVENT_ALL, NULL);

    lv_obj_t *target = ssid[0] ? s_ta_pass : s_ta_ssid;
    lv_keyboard_set_textarea(s_kb, target);
    lv_obj_add_state(target, LV_STATE_FOCUSED);
}

// --------------------------------------------------------------------------
// Network list
// --------------------------------------------------------------------------

typedef struct {
    char ssid[33];
    bool secure;
} ap_choice_t;

static ap_choice_t s_choices[NET_SCAN_MAX];

static void on_network_clicked(lv_event_t *e)
{
    const ap_choice_t *c = lv_event_get_user_data(e);
    dialog_open(c->ssid, c->secure);
}

static void on_other_clicked(lv_event_t *e)
{
    dialog_open("", true);  // hidden network: type the SSID
}

static void list_add_entry(const char *title, const char *subtitle, lv_event_cb_t cb, void *user)
{
    lv_obj_t *item = lv_obj_create(s_list);
    lv_obj_set_size(item, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(item, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(item, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_set_style_bg_color(item, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_color(item, lv_color_hex(COLOR_ROW_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(item, 0, 0);
    lv_obj_set_style_radius(item, 14, 0);
    lv_obj_set_style_pad_all(item, 18, 0);
    lv_obj_set_style_pad_row(item, 4, 0);
    lv_obj_set_flex_flow(item, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_event_cb(item, cb, LV_EVENT_CLICKED, user);

    lv_obj_t *t = label(item, g_ui_font.body, COLOR_TEXT, title);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *s = label(item, g_ui_font.small, COLOR_MUTED, subtitle);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_CLICKABLE);
}

static void list_fill(void)
{
    net_ap_t aps[NET_SCAN_MAX];
    int n = 0;
    net_scan_get(aps, NET_SCAN_MAX, &n);

    char current[33];
    net_get_ssid(current, sizeof(current));

    lv_obj_clean(s_list);
    for (int i = 0; i < n; i++) {
        strlcpy(s_choices[i].ssid, aps[i].ssid, sizeof(s_choices[i].ssid));
        s_choices[i].secure = aps[i].secure;
        char sub[96];
        snprintf(sub, sizeof(sub), "%s · %s%s", signal_text(aps[i].rssi),
                 aps[i].secure ? "gesichert" : "offen",
                 strcmp(aps[i].ssid, current) == 0 ? " · gespeichert" : "");
        list_add_entry(aps[i].ssid, sub, on_network_clicked, &s_choices[i]);
    }
    list_add_entry("Anderes Netzwerk …", "Verstecktes WLAN manuell eingeben", on_other_clicked, NULL);
}

static void start_scan(void)
{
    if (net_scan_start() == ESP_OK) {
        s_shown_scan_state = NET_SCAN_RUNNING;
        lv_label_set_text(s_scan_info, "Suche Netzwerke …");
        lv_obj_remove_flag(s_spinner, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_state(s_scan_btn, LV_STATE_DISABLED);
    } else {
        lv_label_set_text(s_scan_info, "WLAN ist nicht bereit.");
    }
}

static void on_scan_clicked(lv_event_t *e)
{
    start_scan();
}

// --------------------------------------------------------------------------
// Status refresh
// --------------------------------------------------------------------------

static void refresh_status(void)
{
    const net_status_t st = net_get_status();
    char ssid[33];
    net_get_ssid(ssid, sizeof(ssid));

    switch (st.state) {
    case NET_STATE_UNCONFIGURED:
        lv_label_set_text(s_wifi_status, "Kein WLAN eingerichtet. Netzwerk unten auswählen.");
        lv_obj_set_style_text_color(s_wifi_status, lv_color_hex(COLOR_MUTED), 0);
        break;
    case NET_STATE_CONNECTING:
        if (st.failed_attempts > 0 && net_reason_is_auth_failure(st.last_reason)) {
            lv_label_set_text_fmt(s_wifi_status, "Verbindung zu \"%s\" fehlgeschlagen. Passwort prüfen.", ssid);
            lv_obj_set_style_text_color(s_wifi_status, lv_color_hex(COLOR_ERROR), 0);
        } else if (st.failed_attempts > 2) {
            lv_label_set_text_fmt(s_wifi_status, "\"%s\" nicht erreichbar (Grund %d). Neuer Versuch …",
                                  ssid, st.last_reason);
            lv_obj_set_style_text_color(s_wifi_status, lv_color_hex(COLOR_FLIPPED), 0);
        } else {
            lv_label_set_text_fmt(s_wifi_status, "Verbinde mit \"%s\" …", ssid);
            lv_obj_set_style_text_color(s_wifi_status, lv_color_hex(COLOR_TEXT), 0);
        }
        break;
    case NET_STATE_CONNECTED: {
        ip4_addr_t ip = { .addr = st.ip };
        char buf[16];
        lv_label_set_text_fmt(s_wifi_status, "Verbunden mit \"%s\"\nIP-Adresse %s", ssid,
                              ip4addr_ntoa_r(&ip, buf, sizeof(buf)));
        lv_obj_set_style_text_color(s_wifi_status, lv_color_hex(COLOR_REALTIME), 0);
        break;
    }
    }

    const net_scan_state_t scan = net_scan_get(NULL, 0, NULL);
    if (scan != s_shown_scan_state && scan != NET_SCAN_RUNNING) {
        s_shown_scan_state = scan;
        lv_obj_add_flag(s_spinner, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_state(s_scan_btn, LV_STATE_DISABLED);
        if (scan == NET_SCAN_DONE) {
            lv_label_set_text(s_scan_info, "Netzwerk antippen zum Verbinden:");
            list_fill();
        } else if (scan == NET_SCAN_FAILED) {
            lv_label_set_text(s_scan_info, "Suche fehlgeschlagen. Bitte erneut versuchen.");
        }
    }
}

static void timer_cb(lv_timer_t *t)
{
    refresh_status();
}

// --------------------------------------------------------------------------
// Brightness: slider (5..100 %), applied live, saved in NVS when released
// --------------------------------------------------------------------------

#define BL_MIN_PCT 5  // never fully dark, so the slider can always be found again

static lv_obj_t *s_bl_slider;
static lv_obj_t *s_bl_value;

static int brightness_load(void)
{
    uint8_t pct = 100;
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "bright", &pct);
        nvs_close(h);
    }
    return LV_CLAMP(BL_MIN_PCT, pct, 100);
}

static void brightness_save(int pct)
{
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "bright", (uint8_t)pct);
        nvs_commit(h);
        nvs_close(h);
    }
}

void ui_brightness_apply_saved(void)
{
    bsp_display_brightness_set(brightness_load());
}

static void on_brightness_slider(lv_event_t *e)
{
    const int pct = lv_slider_get_value(s_bl_slider);
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED) {
        bsp_display_brightness_set(pct);  // live while dragging
        lv_label_set_text_fmt(s_bl_value, "%d %%", pct);
    } else {
        brightness_save(pct);  // only on release: avoids a flash write per pixel of movement
    }
}

// --------------------------------------------------------------------------
// Screen
// --------------------------------------------------------------------------

static void on_back_clicked(lv_event_t *e)
{
    dialog_close();
    lv_timer_pause(s_timer);
    lv_screen_load(s_home);
}

static void build(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_text_color(s_scr, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_pad_all(s_scr, 24, 0);
    lv_obj_set_style_pad_row(s_scr, 20, 0);
    lv_obj_set_flex_flow(s_scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // Header: back button + title.
    lv_obj_t *header = lv_obj_create(s_scr);
    lv_obj_set_size(header, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_pad_all(header, 0, 0);
    lv_obj_set_style_pad_column(header, 20, 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *back = lv_button_create(header);
    lv_obj_set_size(back, 96, 84);
    lv_obj_set_style_bg_color(back, lv_color_hex(COLOR_ROW), 0);
    lv_obj_set_style_radius(back, 16, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_add_event_cb(back, on_back_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *arrow = label(back, &lv_font_montserrat_32, COLOR_TEXT, LV_SYMBOL_LEFT);
    lv_obj_center(arrow);
    label(header, g_ui_font.title, COLOR_TEXT, "Einstellungen");

    // Wi-Fi card.
    lv_obj_t *wifi = card(s_scr);
    lv_obj_set_flex_grow(wifi, 1);
    label(wifi, g_ui_font.body, COLOR_MUTED, "WLAN");
    s_wifi_status = label(wifi, g_ui_font.body, COLOR_TEXT, "");
    lv_obj_set_width(s_wifi_status, lv_pct(100));
    lv_label_set_long_mode(s_wifi_status, LV_LABEL_LONG_MODE_WRAP);

    lv_obj_t *scan_row = lv_obj_create(wifi);
    lv_obj_set_size(scan_row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(scan_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(scan_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(scan_row, 0, 0);
    lv_obj_set_style_pad_all(scan_row, 0, 0);
    lv_obj_set_style_pad_column(scan_row, 20, 0);
    lv_obj_set_flex_flow(scan_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(scan_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_scan_btn = button(scan_row, "Netzwerke suchen", COLOR_ACCENT, on_scan_clicked);
    s_spinner = lv_spinner_create(scan_row);
    lv_obj_set_size(s_spinner, 56, 56);
    lv_obj_add_flag(s_spinner, LV_OBJ_FLAG_HIDDEN);

    s_scan_info = label(wifi, g_ui_font.small, COLOR_MUTED, "");

    s_list = lv_obj_create(wifi);
    lv_obj_set_width(s_list, lv_pct(100));
    lv_obj_set_flex_grow(s_list, 1);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 0, 0);
    lv_obj_set_style_pad_row(s_list, 10, 0);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);  // the only scrollable part of the screen

    // Info card.
    lv_obj_t *info = card(s_scr);
    label(info, g_ui_font.body, COLOR_MUTED, "Info");
    lv_obj_t *src = label(info, g_ui_font.small, COLOR_TEXT,
                          "Abfahrtsdaten: Wiener Linien (Open Data, CC BY 4.0) und ÖBB.\n"
                          "Zeile auf der Startseite antippen: Gegenrichtung.\n"
                          "Zeile gedrückt halten: die nächsten 12 Abfahrten mit Ziel.\n"
                          "Uhrzeit gedrückt halten: diese Einstellungen.");
    lv_obj_set_width(src, lv_pct(100));
    lv_label_set_long_mode(src, LV_LABEL_LONG_MODE_WRAP);

    // Brightness card.
    lv_obj_t *bl = card(s_scr);
    lv_obj_t *bl_head = lv_obj_create(bl);
    lv_obj_set_size(bl_head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(bl_head, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(bl_head, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bl_head, 0, 0);
    lv_obj_set_style_pad_all(bl_head, 0, 0);
    lv_obj_set_flex_flow(bl_head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bl_head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    label(bl_head, g_ui_font.body, COLOR_MUTED, "Helligkeit");
    const int pct = brightness_load();
    s_bl_value = label(bl_head, g_ui_font.body, COLOR_TEXT, "");
    lv_label_set_text_fmt(s_bl_value, "%d %%", pct);

    s_bl_slider = lv_slider_create(bl);
    lv_obj_set_size(s_bl_slider, lv_pct(94), 24);  // knob overhangs the bar: leave room
    lv_obj_align(s_bl_slider, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_margin_ver(s_bl_slider, 14, 0);
    lv_obj_set_style_pad_all(s_bl_slider, 10, LV_PART_KNOB);  // big enough to grab
    lv_obj_set_style_bg_color(s_bl_slider, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_bl_slider, lv_color_hex(COLOR_TEXT), LV_PART_KNOB);
    lv_slider_set_range(s_bl_slider, BL_MIN_PCT, 100);
    lv_slider_set_value(s_bl_slider, pct, LV_ANIM_OFF);
    lv_obj_add_event_cb(s_bl_slider, on_brightness_slider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_bl_slider, on_brightness_slider, LV_EVENT_RELEASED, NULL);

    s_timer = lv_timer_create(timer_cb, 500, NULL);
    lv_timer_pause(s_timer);
}

void ui_settings_open(void)
{
    if (s_scr == NULL) {
        build();
    }
    s_home = lv_screen_active();
    refresh_status();
    lv_timer_resume(s_timer);
    lv_screen_load(s_scr);
    start_scan();  // show nearby networks right away
}
