#include <time.h>
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "lwip/ip4_addr.h"
#include "net.h"
#include "ui.h"

// Note: the built-in Montserrat fonts only cover ASCII, so no umlauts yet.
// A custom font with German glyphs comes with the departure board (M3).

static lv_obj_t *s_time;
static lv_obj_t *s_date;
static lv_obj_t *s_status;

static const char *const WEEKDAY[] = { "So", "Mo", "Di", "Mi", "Do", "Fr", "Sa" };

static void refresh_cb(lv_timer_t *t)
{
    // Runs inside the LVGL task, so no extra display lock is needed here.
    if (net_time_synced()) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        lv_label_set_text_fmt(s_time, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
        lv_label_set_text_fmt(s_date, "%s, %02d.%02d.%04d",
                              WEEKDAY[tm.tm_wday], tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
    } else {
        lv_label_set_text(s_time, "--:--:--");
        lv_label_set_text(s_date, "Warte auf Uhrzeit ...");
    }

    net_status_t st = net_get_status();
    switch (st.state) {
    case NET_STATE_UNCONFIGURED:
        lv_label_set_text(s_status, "WLAN nicht konfiguriert");
        break;
    case NET_STATE_CONNECTING:
        lv_label_set_text(s_status, "WLAN verbindet ...");
        break;
    case NET_STATE_CONNECTED: {
        ip4_addr_t ip = { .addr = st.ip };
        char buf[16];
        lv_label_set_text_fmt(s_status, "WLAN verbunden  %s", ip4addr_ntoa_r(&ip, buf, sizeof(buf)));
        break;
    }
    }
}

void ui_init(void)
{
    bsp_display_lock(-1);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0f1419), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(0xe6e6e6), 0);

    s_time = lv_label_create(scr);
    lv_obj_set_style_text_font(s_time, &lv_font_montserrat_48, 0);
    lv_obj_align(s_time, LV_ALIGN_TOP_MID, 0, 48);

    s_date = lv_label_create(scr);
    lv_obj_set_style_text_font(s_date, &lv_font_montserrat_24, 0);
    lv_obj_align_to(s_date, s_time, LV_ALIGN_OUT_BOTTOM_MID, 0, 12);

    lv_obj_t *title = lv_label_create(scr);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_32, 0);
    lv_label_set_text(title, "Abfahrten");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 32, 220);

    lv_obj_t *placeholder = lv_label_create(scr);
    lv_obj_set_style_text_font(placeholder, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(placeholder, lv_color_hex(0x8a939c), 0);
    lv_label_set_text(placeholder, "Wiener Linien + OeBB folgen (M2/M3)");
    lv_obj_align_to(placeholder, title, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 16);

    s_status = lv_label_create(scr);
    lv_obj_set_style_text_font(s_status, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_status, lv_color_hex(0x8a939c), 0);
    lv_obj_align(s_status, LV_ALIGN_BOTTOM_LEFT, 32, -24);

    refresh_cb(NULL);
    lv_timer_create(refresh_cb, 500, NULL);

    bsp_display_unlock();
}
