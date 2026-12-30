// Settings, in pages that never scroll (scrolling a whole page redraws the full screen per
// frame, which is slow in software):
//   main page:    brightness (slider + automatic), menu "Verbindungen" and "Info"
//   Verbindungen: Wi-Fi (status, scan, network list - only the list scrolls) and Home Assistant
//   Info:         popup
// Everything here runs in the LVGL task; the Wi-Fi scan runs in its own task inside the net
// component and is polled.

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "lwip/ip4_addr.h"
#include "net.h"
#include "ui_internal.h"
#include "dir_reset.h"
#include "esp_timer.h"
#include "bsp/display.h"
#include "nvs.h"
#include "ambient.h"
#include "ambient_adapt.h"
#include "fermax_io.h"
#include "ha_mqtt.h"
#include "ota.h"

extern const lv_image_dsc_t img_cityjet_desiro;  // ui.c / img_cityjet_desiro.c
extern const lv_image_dsc_t img_wien_type_x;     // ui.c / img_wien_type_x.c

static lv_obj_t *s_scr;           // main settings page
static lv_obj_t *s_conn;          // "Verbindungen" page
static lv_obj_t *s_disp;          // "Präferenzen" page
static lv_obj_t *s_home;
static lv_obj_t *s_conn_summary;  // main page: one-line Wi-Fi / Home Assistant state
static lv_obj_t *s_info;          // info popup (top layer), NULL when closed
static lv_obj_t *s_ota_label;     // info popup: firmware version and update state
static lv_obj_t *s_wifi_status;
static lv_obj_t *s_scan_btn;
static lv_obj_t *s_scan_info;
static lv_obj_t *s_spinner;
static lv_obj_t *s_list;
static lv_timer_t *s_timer;
static lv_obj_t *s_ha_status;
static net_scan_state_t s_shown_scan_state = NET_SCAN_IDLE;

// Password dialog
static lv_obj_t *s_dialog;
static lv_obj_t *s_ta_ssid;
static lv_obj_t *s_ta_pass;
static lv_obj_t *s_ta_user;   // MQTT dialog only
typedef enum { DLG_WIFI, DLG_MQTT } dlg_mode_t;
static dlg_mode_t s_dlg_mode;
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
        s_kb = s_ta_ssid = s_ta_pass = s_ta_user = s_dialog_err = NULL;
    }
}

static void wifi_save(void)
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

static void mqtt_save(void)
{
    // s_ta_ssid holds the broker in the MQTT dialog.
    const char *in = lv_textarea_get_text(s_ta_ssid);
    while (*in == ' ') {
        in++;
    }
    char uri[96];
    if (in[0] == '\0') {
        uri[0] = '\0';  // empty: MQTT off
    } else if (strstr(in, "://")) {
        strlcpy(uri, in, sizeof(uri));
    } else {
        snprintf(uri, sizeof(uri), "mqtt://%s", in);  // "192.168.1.10" -> "mqtt://192.168.1.10"
    }
    const char *pass = lv_textarea_get_text(s_ta_pass);
    const esp_err_t err = ha_mqtt_configure(uri, lv_textarea_get_text(s_ta_user),
                                            pass[0] ? pass : NULL);  // empty = keep stored password
    if (err != ESP_OK) {
        lv_label_set_text_fmt(s_dialog_err, "Speichern fehlgeschlagen (%s).", esp_err_to_name(err));
        return;
    }
    dialog_close();
}

static void dialog_connect(void)
{
    if (s_dlg_mode == DLG_MQTT) {
        mqtt_save();
    } else {
        wifi_save();
    }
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

// Shared dialog frame: dimmed full-screen overlay on the top layer (it floats above the
// settings screen, whose flex column layout would otherwise squeeze it in as a child, and it
// blocks touches to the list behind it) with a panel. Returns the panel for the fields.
static lv_obj_t *dialog_begin(dlg_mode_t mode, const char *title)
{
    dialog_close();
    s_dlg_mode = mode;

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
    label(panel, g_ui_font.title, COLOR_TEXT, title);
    return panel;
}

// Password field with "show password" checkbox.
static void dialog_password_field(lv_obj_t *panel, const char *caption)
{
    label(panel, g_ui_font.small, COLOR_MUTED, caption);
    s_ta_pass = textarea(panel, "", 63);
    lv_textarea_set_password_mode(s_ta_pass, true);

    lv_obj_t *show = lv_checkbox_create(panel);
    lv_checkbox_set_text(show, "Passwort anzeigen");
    lv_obj_set_style_text_font(show, g_ui_font.small, 0);
    lv_obj_set_style_text_color(show, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_add_event_cb(show, on_show_pass_changed, LV_EVENT_VALUE_CHANGED, NULL);
}

// Error line, Cancel/OK buttons and the on-screen keyboard (focused on first_field).
static void dialog_finish(lv_obj_t *panel, const char *ok_text, lv_obj_t *first_field)
{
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
    button(row, ok_text, COLOR_ACCENT, on_connect_clicked);

    // On-screen keyboard (built-in font: it has the key symbols).
    s_kb = lv_keyboard_create(s_dialog);
    lv_obj_set_size(s_kb, lv_pct(100), 460);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_text_font(s_kb, &lv_font_montserrat_24, 0);
    lv_obj_add_event_cb(s_kb, on_kb_event, LV_EVENT_ALL, NULL);

    lv_keyboard_set_textarea(s_kb, first_field);
    lv_obj_add_state(first_field, LV_STATE_FOCUSED);
}

static void dialog_open(const char *ssid, bool secure)
{
    lv_obj_t *panel = dialog_begin(DLG_WIFI, "Mit WLAN verbinden");
    label(panel, g_ui_font.small, COLOR_MUTED, "Netzwerkname (SSID)");
    s_ta_ssid = textarea(panel, ssid, 32);
    dialog_password_field(panel, secure ? "Passwort" : "Passwort (offenes Netz: leer lassen)");
    dialog_finish(panel, "Verbinden", ssid[0] ? s_ta_pass : s_ta_ssid);
}

static void mqtt_dialog_open(void)
{
    lv_obj_t *panel = dialog_begin(DLG_MQTT, "Home Assistant (MQTT)");
    label(panel, g_ui_font.small, COLOR_MUTED, "Broker, z. B. 192.168.1.10 (leer = aus)");
    s_ta_ssid = textarea(panel, ha_mqtt_broker(), 90);
    label(panel, g_ui_font.small, COLOR_MUTED, "Benutzer");
    s_ta_user = textarea(panel, ha_mqtt_user(), 47);
    dialog_password_field(panel, "Passwort (leer lassen = unverändert)");
    dialog_finish(panel, "Speichern", s_ta_ssid);
}

static void on_mqtt_setup_clicked(lv_event_t *e)
{
    mqtt_dialog_open();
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

// Status labels are refreshed every 500 ms. Only touch them when text or colour really
// changes: every update re-lays out the (scrollable) page, which made scrolling stutter.
static void status_set(lv_obj_t *label, uint32_t color, const char *fmt, ...)
{
    char text[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
    const lv_color_t c = lv_color_hex(color);
    if (!lv_color_eq(lv_obj_get_style_text_color(label, 0), c)) {
        lv_obj_set_style_text_color(label, c, 0);
    }
}

static void refresh_status(void)
{
    const net_status_t st = net_get_status();
    char ssid[33];
    net_get_ssid(ssid, sizeof(ssid));

    switch (st.state) {
    case NET_STATE_UNCONFIGURED:
        status_set(s_wifi_status, COLOR_MUTED, "Kein WLAN eingerichtet. Netzwerk unten auswählen.");
        break;
    case NET_STATE_CONNECTING:
        if (st.failed_attempts > 0 && net_reason_is_auth_failure(st.last_reason)) {
            status_set(s_wifi_status, COLOR_ERROR, "Verbindung zu \"%s\" fehlgeschlagen. Passwort prüfen.", ssid);
        } else if (st.failed_attempts > 2) {
            status_set(s_wifi_status, COLOR_FLIPPED, "\"%s\" nicht erreichbar (Grund %d). Neuer Versuch …",
                                  ssid, st.last_reason);
        } else {
            status_set(s_wifi_status, COLOR_TEXT, "Verbinde mit \"%s\" …", ssid);
        }
        break;
    case NET_STATE_CONNECTED: {
        // Signal and chip temperature: read every 5 s (the RSSI is an RPC to the ESP32-C6).
        static int64_t diag_at;
        static int rssi;
        static bool have_rssi, have_temp;
        static float temp;
        if (lv_screen_active() == s_conn && (diag_at == 0 || esp_timer_get_time() - diag_at > 5000000)) {
            diag_at = esp_timer_get_time();
            have_rssi = net_get_rssi(&rssi);
            have_temp = ambient_chip_temp(&temp);
        }
        char diag[64] = "";
        if (have_rssi) {
            snprintf(diag, sizeof(diag), "\nSignal %d dBm (%s)", rssi,
                     rssi >= -60 ? "gut" : rssi >= -70 ? "mittel" : "schwach");
        }
        if (have_temp) {
            const size_t n = strlen(diag);
            snprintf(diag + n, sizeof(diag) - n, "%sChip %.0f °C", have_rssi ? " · " : "\n", temp);
        }
        ip4_addr_t ip = { .addr = st.ip };
        char buf[16];
        status_set(s_wifi_status, COLOR_REALTIME, "Verbunden mit \"%s\"\nIP-Adresse %s%s", ssid,
                              ip4addr_ntoa_r(&ip, buf, sizeof(buf)), diag);
        break;
    }
    }

    if (s_ha_status) {
        switch (ha_mqtt_state()) {
        case HA_STATE_DISABLED:
            status_set(s_ha_status, COLOR_MUTED, "Nicht eingerichtet.");
            break;
        case HA_STATE_CONNECTING:
            status_set(s_ha_status, COLOR_TEXT, "Verbinde mit %s ...", ha_mqtt_broker());
            break;
        case HA_STATE_CONNECTED:
            status_set(s_ha_status, COLOR_REALTIME, "Verbunden mit %s", ha_mqtt_broker());
            break;
        }
    }

    if (s_conn_summary) {
        const ha_state_t ha = ha_mqtt_state();
        const char *wifi_txt = st.state == NET_STATE_CONNECTED    ? "verbunden"
                               : st.state == NET_STATE_CONNECTING ? "verbinde …"
                                                                  : "nicht eingerichtet";
        const char *ha_txt = ha == HA_STATE_CONNECTED    ? "verbunden"
                             : ha == HA_STATE_CONNECTING ? "verbinde …"
                                                         : "aus";
        status_set(s_conn_summary, COLOR_MUTED, "WLAN %s · Home Assistant %s", wifi_txt, ha_txt);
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

static void ota_refresh(void);

static void timer_cb(lv_timer_t *t)
{
    refresh_status();
    ota_refresh();
}

// --------------------------------------------------------------------------
// Brightness: manual (slider 0..100 %) or automatic from the VEML7700 light sensor.
// In automatic mode, moving the slider (or setting the brightness from Home Assistant) keeps
// automatic on: the value is held while the light stays about the same and the curve learns
// it (ambient_adapt.h). Saved in NVS, reported to Home Assistant.
// --------------------------------------------------------------------------

#define BL_MIN_PCT   0   // 0 % = backlight PWM off (screen dark; touch still works)
#define BL_RAMP_MS   40  // automatic mode: the backlight glides towards the target (ambient_ramp)

static lv_obj_t *s_bl_slider;
static lv_obj_t *s_bl_value;
static lv_obj_t *s_bl_auto_sw;
static lv_obj_t *s_bl_lux;
static lv_obj_t *s_bl_reset;   // "Anpassung zurücksetzen" on the Präferenzen page (only with sensor)
static int s_bl_manual = 100;  // manual setting
static bool s_bl_auto;         // automatic mode (only with sensor)
static int s_bl_current = -1;  // what the backlight is set to right now
static adapt_t s_bl_adapt;     // learned curve, hold and hysteresis
static int s_bl_reported = -1; // last automatic target sent to Home Assistant
static int s_bl_target = -1;   // automatic target the ramp glides to (-1 = none)
static float s_bl_pos;         // ramp position in percent (fractions between duty steps)
static lv_timer_t *s_bl_ramp;

static void bl_apply(int pct)
{
    if (pct != s_bl_current) {
        s_bl_current = pct;
        bsp_display_brightness_set(pct);
    }
}

static void bl_save(void)
{
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "bright", (uint8_t)s_bl_manual);
        nvs_set_u8(h, "bauto", s_bl_auto ? 1 : 0);
        nvs_set_blob(h, "bcurve", &s_bl_adapt.curve, sizeof(s_bl_adapt.curve));
        nvs_commit(h);
        nvs_close(h);
    }
}

static void bl_refresh_widgets(void)
{
    if (s_bl_slider == NULL) {
        return;  // settings screen not built yet
    }
    if (lv_obj_has_state(s_bl_slider, LV_STATE_PRESSED)) {
        // being dragged: on_brightness_slider shows the value
    } else if (s_bl_auto) {
        lv_slider_set_value(s_bl_slider, LV_MAX(s_bl_current, BL_MIN_PCT), LV_ANIM_OFF);
        lv_label_set_text_fmt(s_bl_value, "Auto %d %%", LV_MAX(s_bl_current, BL_MIN_PCT));
    } else {
        lv_slider_set_value(s_bl_slider, s_bl_manual, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_bl_value, "%d %%", s_bl_manual);
    }
    if (s_bl_reset) {
        lv_obj_set_state(s_bl_reset, LV_STATE_DISABLED, !adapt_curve_learned(&s_bl_adapt.curve));
    }
    if (s_bl_auto_sw) {
        if (s_bl_auto) {
            lv_obj_add_state(s_bl_auto_sw, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(s_bl_auto_sw, LV_STATE_CHECKED);
        }
    }
}

void ui_brightness_init(void)
{
    uint8_t pct = 100, autob = 0;
    adapt_curve_t curve = { 0 };
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "bright", &pct);
        nvs_get_u8(h, "bauto", &autob);
        size_t len = sizeof(curve);
        if (nvs_get_blob(h, "bcurve", &curve, &len) != ESP_OK || len != sizeof(curve)) {
            memset(&curve, 0, sizeof(curve));
        }
        nvs_close(h);
    }
    adapt_init(&s_bl_adapt, &curve);
    s_bl_manual = LV_CLAMP(BL_MIN_PCT, pct, 100);
    s_bl_auto = autob && ambient_present();
    bl_apply(s_bl_manual);
    ha_mqtt_report_brightness(s_bl_manual);
    ha_mqtt_report_auto_brightness(s_bl_auto);
}

void ui_brightness_set_manual(int pct)
{
    s_bl_manual = LV_CLAMP(BL_MIN_PCT, pct, 100);
    if (s_bl_auto) {
        // Automatic stays on: hold this value while the light stays, and learn it.
        adapt_user_set(&s_bl_adapt, ambient_lux(), s_bl_manual);
        s_bl_reported = s_bl_manual;
        s_bl_target = s_bl_manual;
    }
    bl_apply(s_bl_manual);
    bl_save();
    bl_refresh_widgets();
    ha_mqtt_report_brightness(s_bl_manual);
}

static void ui_brightness_reset_learned(void)
{
    adapt_reset(&s_bl_adapt);
    bl_save();
    bl_refresh_widgets();  // the backlight follows within the next seconds
}

void ui_brightness_set_auto(bool on)
{
    s_bl_auto = on && ambient_present();
    if (s_bl_auto) {
        const adapt_curve_t curve = s_bl_adapt.curve;  // start fresh from the (learned) curve
        adapt_init(&s_bl_adapt, &curve);
        s_bl_reported = -1;
    } else {
        s_bl_target = -1;
        bl_apply(s_bl_manual);
    }
    bl_save();
    bl_refresh_widgets();
    ha_mqtt_report_auto_brightness(s_bl_auto);
}

static void bl_ramp_cb(lv_timer_t *t)
{
    const bool dragging = s_bl_slider && lv_obj_has_state(s_bl_slider, LV_STATE_PRESSED);
    if (!s_bl_auto || s_bl_target < 0 || dragging || fabsf(s_bl_pos - s_bl_current) > 1.0f) {
        s_bl_pos = (float)s_bl_current;  // set elsewhere (slider, Home Assistant): start from there
    }
    if (!s_bl_auto || s_bl_target < 0 || dragging || s_bl_target == s_bl_current) {
        return;
    }
    s_bl_pos = ambient_ramp(s_bl_pos, (float)s_bl_target, BL_RAMP_MS);
    bl_apply((int)lroundf(s_bl_pos));
}

void ui_brightness_tick(void)
{
    if (s_bl_ramp == NULL) {
        s_bl_pos = (float)s_bl_current;
        s_bl_ramp = lv_timer_create(bl_ramp_cb, BL_RAMP_MS, NULL);
    }
    const float lux = ambient_lux();
    if (lux >= 0) {
        ha_mqtt_report_lux(lux);
    }
    if (s_bl_lux) {
        if (lux >= 0) {
            lv_label_set_text_fmt(s_bl_lux, "%.0f lx", lux);
        } else {
            lv_label_set_text(s_bl_lux, "");
        }
    }
    if (s_bl_auto) {
        const int target = adapt_update(&s_bl_adapt, lux, 1000);
        const bool dragging = s_bl_slider && lv_obj_has_state(s_bl_slider, LV_STATE_PRESSED);
        s_bl_target = dragging ? -1 : target;  // bl_ramp_cb glides there
        if (target >= 0 && !dragging) {
            if (target != s_bl_reported) {
                s_bl_reported = target;  // the target, not every step of the ramp
                ha_mqtt_report_brightness(target);
            }
        }
        bl_refresh_widgets();
    }
}

static void on_brightness_slider(lv_event_t *e)
{
    const int pct = lv_slider_get_value(s_bl_slider);
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED) {
        bl_apply(pct);  // live while dragging
        lv_label_set_text_fmt(s_bl_value, "%d %%", pct);
    } else {
        ui_brightness_set_manual(pct);  // on release: save + report (one flash write)
    }
}

static void on_brightness_auto(lv_event_t *e)
{
    ui_brightness_set_auto(lv_obj_has_state(s_bl_auto_sw, LV_STATE_CHECKED));
}

static void on_brightness_reset(lv_event_t *e)
{
    ui_brightness_reset_learned();
}

// --------------------------------------------------------------------------
// Train type icons in the detail view, S-Bahn and U-Bahn separately (on/off, saved in NVS)
// --------------------------------------------------------------------------

typedef struct {
    const char *key;   // NVS key in namespace "ui"
    int on;            // -1 = not loaded yet
    lv_obj_t *img;     // settings: example icon, dimmed when off
} icon_setting_t;

enum { ICONS_SBAHN, ICONS_UBAHN };
static icon_setting_t s_icon_set[] = {
    [ICONS_SBAHN] = { "trainico", -1, NULL },  // key from when there was only the S-Bahn
    [ICONS_UBAHN] = { "ubahnico", -1, NULL },
};

static bool icon_setting(int i)
{
    icon_setting_t *st = &s_icon_set[i];
    if (st->on < 0) {
        uint8_t v = 1;  // default: on
        nvs_handle_t h;
        if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK) {
            nvs_get_u8(h, st->key, &v);
            nvs_close(h);
        }
        st->on = v ? 1 : 0;
    }
    return st->on == 1;
}

bool ui_sbahn_icons_enabled(void)
{
    return icon_setting(ICONS_SBAHN);
}

bool ui_ubahn_icons_enabled(void)
{
    return icon_setting(ICONS_UBAHN);
}

static void on_icons_switch(lv_event_t *e)
{
    icon_setting_t *st = &s_icon_set[(int)(intptr_t)lv_event_get_user_data(e)];
    st->on = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED) ? 1 : 0;
    lv_obj_set_style_image_opa(st->img, st->on ? LV_OPA_COVER : LV_OPA_40, 0);
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, st->key, (uint8_t)st->on);
        nvs_commit(h);
        nvs_close(h);
    }
}

// --------------------------------------------------------------------------
// Time until a tapped direction goes back to the default: slider, or off = stays until tapped
// again (saved in NVS)
// --------------------------------------------------------------------------

static lv_obj_t *s_dir_slider;  // in steps of DIR_RESET_STEP minutes
static lv_obj_t *s_dir_value;
static int s_dir_min = -1;      // slider value in minutes (kept while switched off), -1 = not loaded yet
static bool s_dir_auto = true;  // go back at all

static void dir_load(void)
{
    if (s_dir_min >= 0) {
        return;
    }
    uint8_t minutes = DIR_RESET_DEFAULT, on = 1;
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "dirmin", &minutes);
        nvs_get_u8(h, "dirauto", &on);
        nvs_close(h);
    }
    s_dir_min = dir_reset_clamp(minutes);
    s_dir_auto = on != 0;
}

int ui_dir_reset_minutes(void)
{
    dir_load();
    return s_dir_auto ? s_dir_min : DIR_RESET_NEVER;
}

static void dir_save(void)
{
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "dirmin", (uint8_t)s_dir_min);
        nvs_set_u8(h, "dirauto", s_dir_auto ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void dir_refresh_widgets(void)
{
    lv_obj_set_state(s_dir_slider, LV_STATE_DISABLED, !s_dir_auto);
    if (s_dir_auto) {
        lv_label_set_text_fmt(s_dir_value, "%d min", s_dir_min);
    } else {
        lv_label_set_text(s_dir_value, "nie");
    }
}

static void on_dir_slider(lv_event_t *e)
{
    const int minutes = lv_slider_get_value(s_dir_slider) * DIR_RESET_STEP;
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED) {
        lv_label_set_text_fmt(s_dir_value, "%d min", minutes);  // live while dragging
    } else if (minutes != s_dir_min) {
        s_dir_min = minutes;  // on release: one flash write
        dir_save();
    }
}

static void on_dir_switch(lv_event_t *e)
{
    s_dir_auto = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    dir_save();
    dir_refresh_widgets();
}

// --------------------------------------------------------------------------
// Relay type of the buzzer mute output (OC2): saved and applied by fermax_io
// --------------------------------------------------------------------------

static void on_relay_switch(lv_event_t *e)
{
    fermax_io_set_buzzer_normally_open(lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED));
}

// --------------------------------------------------------------------------
// Pages
// --------------------------------------------------------------------------

static lv_obj_t *plain_row(lv_obj_t *parent)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 20, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return row;
}

/** A settings page: fixed (non-scrolling) column with a back button and a title. */
static lv_obj_t *page_create(const char *title, lv_event_cb_t on_back)
{
    lv_obj_t *page = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(page, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_text_color(page, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_set_style_pad_all(page, 24, 0);
    lv_obj_set_style_pad_row(page, 20, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *header = plain_row(page);
    lv_obj_t *back = lv_button_create(header);
    lv_obj_set_size(back, 96, 84);
    lv_obj_set_style_bg_color(back, lv_color_hex(COLOR_ROW), 0);
    lv_obj_set_style_radius(back, 16, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_add_event_cb(back, on_back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *arrow = label(back, &lv_font_montserrat_32, COLOR_TEXT, LV_SYMBOL_LEFT);
    lv_obj_center(arrow);
    label(header, g_ui_font.title, COLOR_TEXT, title);
    return page;
}

/** Menu entry: title, optional subtitle, arrow on the right. Returns the subtitle label. */
static lv_obj_t *menu_entry(lv_obj_t *parent, const char *title, const char *subtitle, lv_event_cb_t cb)
{
    lv_obj_t *item = lv_obj_create(parent);
    lv_obj_set_size(item, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(item, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(item, lv_color_hex(COLOR_ROW), 0);
    lv_obj_set_style_bg_color(item, lv_color_hex(COLOR_ROW_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(item, 0, 0);
    lv_obj_set_style_radius(item, 18, 0);
    lv_obj_set_style_pad_all(item, 24, 0);
    lv_obj_set_style_pad_column(item, 16, 0);
    lv_obj_set_flex_flow(item, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(item, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_event_cb(item, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *texts = lv_obj_create(item);
    lv_obj_set_height(texts, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(texts, 1);
    lv_obj_remove_flag(texts, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(texts, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(texts, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(texts, 0, 0);
    lv_obj_set_style_pad_all(texts, 0, 0);
    lv_obj_set_style_pad_row(texts, 6, 0);
    lv_obj_set_flex_flow(texts, LV_FLEX_FLOW_COLUMN);
    label(texts, g_ui_font.body, COLOR_TEXT, title);
    lv_obj_t *sub = label(texts, g_ui_font.small, COLOR_MUTED, subtitle);
    lv_obj_set_width(sub, lv_pct(100));
    lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_WRAP);

    label(item, &lv_font_montserrat_32, COLOR_MUTED, LV_SYMBOL_RIGHT);
    return sub;
}

// ---- Info popup ----

static void info_close(void)
{
    if (s_info) {
        lv_obj_delete_async(s_info);  // may run inside an event of the popup itself
        s_info = NULL;
        s_ota_label = NULL;
    }
}

static void on_info_close(lv_event_t *e)
{
    info_close();
}

// Firmware line of the info popup (refreshed by the settings timer while it is open).
static void ota_refresh(void)
{
    if (s_ota_label == NULL) {
        return;
    }
    const ota_status_t st = ota_get_status();
    char state[96];
    switch (st.state) {
    case OTA_STATE_CHECKING:    snprintf(state, sizeof(state), "suche Update …"); break;
    case OTA_STATE_UP_TO_DATE:  snprintf(state, sizeof(state), "aktuell"); break;
    case OTA_STATE_AVAILABLE:   snprintf(state, sizeof(state), "%s verfügbar", st.latest); break;
    case OTA_STATE_DOWNLOADING: snprintf(state, sizeof(state), "lade %s: %d %%", st.latest, st.progress); break;
    case OTA_STATE_FAILED:      snprintf(state, sizeof(state), "Update-Prüfung fehlgeschlagen"); break;
    default:                    snprintf(state, sizeof(state), "noch nicht geprüft"); break;
    }
    if (strcmp(lv_label_get_text(s_ota_label), state) != 0) {
        lv_label_set_text(s_ota_label, state);
    }
}

static void on_ota_auto_switch(lv_event_t *e)
{
    ota_set_auto(lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED));
}

static void on_ota_clicked(lv_event_t *e)
{
    ota_check_now(true);  // installs a newer release, also over a development build
}

// Info popup layout: section title ("BEDIENUNG"), thin divider, and "key  value" lines.
static void info_section(lv_obj_t *panel, const char *title, bool divider)
{
    if (divider) {
        lv_obj_t *line = lv_obj_create(panel);
        lv_obj_remove_style_all(line);
        lv_obj_set_size(line, lv_pct(100), 2);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(line, lv_color_hex(COLOR_ROW_PRESS), 0);
        lv_obj_set_style_margin_top(line, 4, 0);
    }
    lv_obj_t *l = label(panel, g_ui_font.small, COLOR_ACCENT, title);
    lv_obj_set_style_text_letter_space(l, 2, 0);
}

static lv_obj_t *info_line(lv_obj_t *panel, const char *key, const char *value)
{
    lv_obj_t *row = plain_row(panel);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_t *k = label(row, g_ui_font.small, COLOR_MUTED, key);
    lv_obj_set_width(k, 210);
    lv_obj_t *v = label(row, g_ui_font.small, COLOR_TEXT, value);
    lv_obj_set_flex_grow(v, 1);
    lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_WRAP);
    return v;
}

static void on_info_clicked(lv_event_t *e)
{
    info_close();
    s_info = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_info, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_info, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_info, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_info, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_info, 0, 0);
    lv_obj_set_style_radius(s_info, 0, 0);
    lv_obj_set_style_text_color(s_info, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_add_event_cb(s_info, on_info_close, LV_EVENT_CLICKED, NULL);  // tap outside: close

    lv_obj_t *panel = card(s_info);
    lv_obj_set_width(panel, 720 - 48);
    lv_obj_center(panel);
    lv_obj_set_style_pad_row(panel, 12, 0);
    label(panel, g_ui_font.title, COLOR_TEXT, "Info");

    info_section(panel, "BEDIENUNG", false);
    char help[64];
    dir_reset_help(help, sizeof(help), ui_dir_reset_minutes());
    info_line(panel, "Zeile antippen", help);
    info_line(panel, "Zeile halten", "Die nächsten 15 Abfahrten mit Ziel");
    info_line(panel, "Klingel halten", "Gegensprechanlage und Türklingel einzeln");
    info_line(panel, "Uhrzeit halten", "Einstellungen");

    info_section(panel, "FIRMWARE", true);
    info_line(panel, "Version", ota_running_version());
    s_ota_label = info_line(panel, "Status", "");
    ota_refresh();

    lv_obj_t *auto_row = plain_row(panel);
    lv_obj_t *auto_lbl = label(auto_row, g_ui_font.body, COLOR_TEXT, "Automatische Updates");
    lv_obj_set_flex_grow(auto_lbl, 1);
    lv_obj_t *auto_sw = lv_switch_create(auto_row);
    lv_obj_set_size(auto_sw, 96, 50);
    lv_obj_set_style_bg_color(auto_sw, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (ota_auto_enabled()) {
        lv_obj_add_state(auto_sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(auto_sw, on_ota_auto_switch, LV_EVENT_VALUE_CHANGED, NULL);
    // Installs a newer release right away (also over a development build).
    lv_obj_t *upd = button(panel, "Jetzt aktualisieren", COLOR_ROW_PRESS, on_ota_clicked);
    lv_obj_set_height(upd, 64);

    info_section(panel, "QUELLEN", true);
    info_line(panel, "Abfahrten", "Wiener Linien (Open Data, CC BY 4.0) und ÖBB");
    info_line(panel, "Symbole", "Material Design Icons (Pictogrammers, Apache 2.0)");
    info_line(panel, "Schrift", "Montserrat (SIL OFL 1.1)");

    lv_obj_t *row = plain_row(panel);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_margin_top(row, 8, 0);
    button(row, "Schließen", COLOR_ACCENT, on_info_close);
}

// ---- Navigation ----

static void on_main_back(lv_event_t *e)
{
    dialog_close();
    info_close();
    lv_timer_pause(s_timer);
    lv_screen_load(s_home);
}

static void on_conn_back(lv_event_t *e)
{
    dialog_close();
    lv_screen_load(s_scr);
}

static void on_conn_clicked(lv_event_t *e)
{
    refresh_status();
    lv_screen_load(s_conn);
    start_scan();  // show nearby networks right away
}

static void on_disp_back(lv_event_t *e)
{
    lv_screen_load(s_scr);
}

static void on_disp_clicked(lv_event_t *e)
{
    lv_screen_load(s_disp);
}

// ---- Main page ----

static void build_main(void)
{
    s_scr = page_create("Einstellungen", on_main_back);

    // Brightness card: slider and automatic switch.
    lv_obj_t *bl = card(s_scr);
    lv_obj_t *bl_head = plain_row(bl);
    lv_obj_set_flex_align(bl_head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    label(bl_head, g_ui_font.body, COLOR_MUTED, "Helligkeit");
    s_bl_value = label(bl_head, g_ui_font.body, COLOR_TEXT, "");

    s_bl_slider = lv_slider_create(bl);
    lv_obj_set_size(s_bl_slider, lv_pct(94), 24);  // knob overhangs the bar: leave room
    lv_obj_set_style_margin_ver(s_bl_slider, 14, 0);
    lv_obj_set_style_pad_all(s_bl_slider, 10, LV_PART_KNOB);  // big enough to grab
    lv_obj_set_style_bg_color(s_bl_slider, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_bl_slider, lv_color_hex(COLOR_TEXT), LV_PART_KNOB);
    lv_slider_set_range(s_bl_slider, BL_MIN_PCT, 100);
    lv_obj_add_event_cb(s_bl_slider, on_brightness_slider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_bl_slider, on_brightness_slider, LV_EVENT_RELEASED, NULL);

    lv_obj_t *auto_row = plain_row(bl);
    s_bl_auto_sw = lv_switch_create(auto_row);
    lv_obj_set_size(s_bl_auto_sw, 96, 50);
    lv_obj_set_style_bg_color(s_bl_auto_sw, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(s_bl_auto_sw, on_brightness_auto, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_t *auto_lbl = label(auto_row, g_ui_font.body, COLOR_TEXT, "Automatisch");
    lv_obj_set_flex_grow(auto_lbl, 1);
    if (ambient_present()) {
        s_bl_lux = label(auto_row, g_ui_font.small, COLOR_MUTED, "");
    } else {
        // Without the VEML7700 there is nothing to follow: show the switch, but greyed out.
        lv_obj_add_state(s_bl_auto_sw, LV_STATE_DISABLED);
        lv_obj_set_style_text_color(auto_lbl, lv_color_hex(COLOR_MUTED), 0);
        label(auto_row, g_ui_font.small, COLOR_MUTED, "kein Lichtsensor");
    }
    bl_refresh_widgets();

    // Menu.
    menu_entry(s_scr, "Präferenzen", ambient_present() ? "Gegenrichtung, Zugtyp-Symbole, gelernte Helligkeit"
                                                        : "Gegenrichtung und Zugtyp-Symbole",
               on_disp_clicked);
    s_conn_summary = menu_entry(s_scr, "Verbindungen", "", on_conn_clicked);
    menu_entry(s_scr, "Info", "Bedienung und Datenquellen", on_info_clicked);
}

// ---- Präferenzen page ----

// Switch, title + subtitle, example icon (dimmed when off).
static void icon_switch_row(lv_obj_t *parent, int which, const char *title, const char *subtitle,
                            const lv_image_dsc_t *img)
{
    lv_obj_t *row = plain_row(parent);
    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, 96, 50);
    lv_obj_set_style_bg_color(sw, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (icon_setting(which)) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(sw, on_icons_switch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)which);
    lv_obj_t *txt = lv_obj_create(row);
    lv_obj_set_height(txt, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(txt, 1);
    lv_obj_remove_flag(txt, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(txt, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(txt, 0, 0);
    lv_obj_set_style_pad_all(txt, 0, 0);
    lv_obj_set_style_pad_row(txt, 4, 0);
    lv_obj_set_flex_flow(txt, LV_FLEX_FLOW_COLUMN);
    label(txt, g_ui_font.body, COLOR_TEXT, title);
    lv_obj_t *sub = label(txt, g_ui_font.small, COLOR_MUTED, subtitle);
    lv_obj_set_width(sub, lv_pct(100));
    lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_t *icon = lv_image_create(row);
    lv_image_set_src(icon, img);
    lv_obj_set_style_image_opa(icon, icon_setting(which) ? LV_OPA_COVER : LV_OPA_40, 0);
    s_icon_set[which].img = icon;
}

static void build_disp(void)
{
    s_disp = page_create("Präferenzen", on_disp_back);

    // Back to the default direction after a tap: slider and switch, like the brightness card.
    lv_obj_t *d = card(s_disp);
    lv_obj_t *head = plain_row(d);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    label(head, g_ui_font.body, COLOR_MUTED, "Gegenrichtung zurücksetzen");
    s_dir_value = label(head, g_ui_font.body, COLOR_TEXT, "");

    s_dir_slider = lv_slider_create(d);
    lv_obj_set_size(s_dir_slider, lv_pct(94), 24);  // knob overhangs the bar: leave room
    lv_obj_set_style_margin_ver(s_dir_slider, 14, 0);
    lv_obj_set_style_pad_all(s_dir_slider, 10, LV_PART_KNOB);  // big enough to grab
    lv_obj_set_style_bg_color(s_dir_slider, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_dir_slider, lv_color_hex(COLOR_TEXT), LV_PART_KNOB);
    lv_obj_set_style_opa(s_dir_slider, LV_OPA_40, LV_STATE_DISABLED);  // "nie"
    lv_slider_set_range(s_dir_slider, DIR_RESET_MIN / DIR_RESET_STEP, DIR_RESET_MAX / DIR_RESET_STEP);
    dir_load();
    lv_slider_set_value(s_dir_slider, s_dir_min / DIR_RESET_STEP, LV_ANIM_OFF);
    lv_obj_add_event_cb(s_dir_slider, on_dir_slider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_dir_slider, on_dir_slider, LV_EVENT_RELEASED, NULL);

    lv_obj_t *dir_row = plain_row(d);
    lv_obj_t *dir_sw = lv_switch_create(dir_row);
    lv_obj_set_size(dir_sw, 96, 50);
    lv_obj_set_style_bg_color(dir_sw, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (s_dir_auto) {
        lv_obj_add_state(dir_sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(dir_sw, on_dir_switch, LV_EVENT_VALUE_CHANGED, NULL);
    label(dir_row, g_ui_font.body, COLOR_TEXT, "Automatisch");
    dir_refresh_widgets();

    lv_obj_t *c = card(s_disp);
    label(c, g_ui_font.body, COLOR_MUTED, "Zugtyp-Symbole in der Detailansicht");
    icon_switch_row(c, ICONS_SBAHN, "S-Bahn", "Cityjet Desiro ML oder Doppelstock", &img_cityjet_desiro);
    icon_switch_row(c, ICONS_UBAHN, "U-Bahn", "Typ X (stufenlos) oder Typ U", &img_wien_type_x);

    if (ambient_present()) {
        // Automatic brightness learns from the slider (ambient_adapt.h); this forgets it.
        lv_obj_t *b = card(s_disp);
        label(b, g_ui_font.body, COLOR_MUTED, "Automatische Helligkeit");
        lv_obj_t *t = label(b, g_ui_font.small, COLOR_MUTED, "Merkt sich den Regler je Umgebungslicht");
        lv_obj_set_width(t, lv_pct(100));
        lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
        s_bl_reset = button(b, "Anpassung zurücksetzen", COLOR_ROW_PRESS, on_brightness_reset);
        lv_obj_set_height(s_bl_reset, 64);
        bl_refresh_widgets();
    }

    // Which relay mutes the Fermax buzzer: has to match the hardware, set once.
    lv_obj_t *r = card(s_disp);
    label(r, g_ui_font.body, COLOR_MUTED, "Klingelrelais");
    lv_obj_t *row = plain_row(r);
    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, 96, 50);
    lv_obj_set_style_bg_color(sw, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (fermax_io_buzzer_normally_open()) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(sw, on_relay_switch, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_t *lbl = label(row, g_ui_font.body, COLOR_TEXT, "Relais ist ein Schließer (NO)");
    lv_obj_set_flex_grow(lbl, 1);
    lv_obj_t *note = label(r, g_ui_font.small, COLOR_MUTED,
                           "Aus: Öffner (NC), z. B. CPC1117N\n"
                           "Ein: Schließer (NO), z. B. Grove M281. Die Klingel bleibt dann stumm, "
                           "solange das Gerät aus ist oder startet.");
    lv_obj_set_width(note, lv_pct(100));
    lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);
}

// ---- Verbindungen page ----

static void build_conn(void)
{
    s_conn = page_create("Verbindungen", on_conn_back);

    // Wi-Fi card: takes the remaining height; inside it only the network list scrolls.
    lv_obj_t *wifi = card(s_conn);
    lv_obj_set_flex_grow(wifi, 1);
    label(wifi, g_ui_font.body, COLOR_MUTED, "WLAN");
    s_wifi_status = label(wifi, g_ui_font.body, COLOR_TEXT, "");
    lv_obj_set_width(s_wifi_status, lv_pct(100));
    lv_label_set_long_mode(s_wifi_status, LV_LABEL_LONG_MODE_WRAP);

    lv_obj_t *scan_row = plain_row(wifi);
    s_scan_btn = button(scan_row, "Netzwerke suchen", COLOR_ACCENT, on_scan_clicked);
    s_spinner = lv_spinner_create(scan_row);
    lv_obj_set_size(s_spinner, 56, 56);
    lv_obj_add_flag(s_spinner, LV_OBJ_FLAG_HIDDEN);

    s_scan_info = label(wifi, g_ui_font.small, COLOR_MUTED, "");

    s_list = lv_obj_create(wifi);
    lv_obj_set_width(s_list, lv_pct(100));
    lv_obj_set_flex_grow(s_list, 1);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_remove_flag(s_list, LV_OBJ_FLAG_SCROLL_CHAIN);  // the page itself never scrolls
    lv_obj_set_style_bg_opa(s_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 0, 0);
    lv_obj_set_style_pad_row(s_list, 10, 0);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);

    // Home Assistant card.
    lv_obj_t *ha = card(s_conn);
    label(ha, g_ui_font.body, COLOR_MUTED, "Home Assistant");
    s_ha_status = label(ha, g_ui_font.small, COLOR_TEXT, "");
    lv_obj_set_width(s_ha_status, lv_pct(100));
    lv_label_set_long_mode(s_ha_status, LV_LABEL_LONG_MODE_WRAP);
    button(ha, "Einrichten", COLOR_ACCENT, on_mqtt_setup_clicked);
}

void ui_settings_open(void)
{
    if (s_scr == NULL) {
        build_main();
        build_conn();
        build_disp();
        s_timer = lv_timer_create(timer_cb, 500, NULL);
    }
    s_home = lv_screen_active();
    refresh_status();
    lv_timer_resume(s_timer);
    lv_screen_load(s_scr);
}
