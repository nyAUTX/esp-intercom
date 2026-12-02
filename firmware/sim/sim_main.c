// esp-intercom PC simulator: the firmware's UI and departure logic in an SDL2 window.
// The mouse is the touchscreen (click = tap, hold the button = long press).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <SDL2/SDL.h>
#include "lvgl.h"
#include "src/drivers/sdl/lv_sdl_private.h"  // lv_sdl_window_t (zoom)
#include "bsp/display.h"
#include "esp_log.h"
#include "ha_mqtt.h"
#include "net.h"
#include "nvs.h"
#include "ota.h"
#include "sim.h"
#include "transit.h"
#include "ui.h"
#include "ambient.h"

#define DISP_W 720
#define DISP_H 1280

sim_options_t g_sim = { .wifi = NET_STATE_CONNECTED, .ha_connected = true, .lux = 150.0f };

static const char *TAG = "sim";
static lv_display_t *s_disp;

static void usage(void)
{
    printf("esp-intercom simulator\n\n"
           "  --fixtures [DIR]   recorded responses instead of live data (default: firmware/test/fixtures),\n"
           "                     shifted so they start now\n"
           "  --mock             start with all mock data on (CONFIG_TRANSIT_MOCK_DISRUPTIONS);\n"
           "                     each one can be switched in the control window\n"
           "  --no-controls      no control window (F2 in the simulator window toggles it)\n"
           "  --wifi STATE       connected (default) | connecting | off\n"
           "  --lux N            simulated ambient light in lux (default 150)\n"
           "  --no-light-sensor  board without the light sensor\n"
           "  --zoom F           window scale (default: fit the screen height, at most 1)\n"
           "  --nvs FILE         settings store (default: sim_nvs.txt next to the .exe)\n"
           "  --script \"CMDS\"    scripted input, ';'-separated, coordinates in display pixels (720x1280):\n"
           "                     wait MS | tap X Y | hold X Y MS | resize W H | shot FILE.bmp | quit\n"
           "  --verbose          log every HTTP request\n");
}

// ---------------------------------------------------------------------------
// Scripted input: a second pointer device driven by --script
// ---------------------------------------------------------------------------

static char *s_script;           // remaining commands
static uint32_t s_step_until;    // lv_tick of the end of the current wait / press
static bool s_pressed;
static lv_point_t s_point;

static void script_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    data->point = s_point;
    data->state = s_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

// RGB565 framebuffer -> 24-bit BMP.
static void screenshot(lv_display_t *disp, const char *path)
{
    lv_refr_now(disp);
    lv_draw_buf_t *buf = disp ? lv_display_get_buf_active(disp) : NULL;
    if (buf == NULL) {
        ESP_LOGE(TAG, "no framebuffer");
        return;
    }
    const int w = (int)buf->header.w, h = (int)buf->header.h, stride = (int)buf->header.stride;
    const int row = (w * 3 + 3) & ~3;
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        ESP_LOGE(TAG, "cannot write %s", path);
        return;
    }
    const uint32_t size = 54 + (uint32_t)row * h;
    uint8_t hdr[54] = { 'B', 'M' };
    memcpy(hdr + 2, &size, 4);
    hdr[10] = 54;
    hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    const int neg_h = -h;  // top-down
    memcpy(hdr + 22, &neg_h, 4);
    hdr[26] = 1;
    hdr[28] = 24;
    fwrite(hdr, 1, sizeof(hdr), f);
    uint8_t *line = calloc(1, (size_t)row);
    for (int y = 0; y < h; y++) {
        const uint16_t *px = (const uint16_t *)(buf->data + (size_t)y * stride);
        for (int x = 0; x < w; x++) {
            const uint16_t c = px[x];
            line[x * 3 + 0] = (uint8_t)((c & 0x1f) << 3);
            line[x * 3 + 1] = (uint8_t)(((c >> 5) & 0x3f) << 2);
            line[x * 3 + 2] = (uint8_t)((c >> 11) << 3);
        }
        fwrite(line, 1, (size_t)row, f);
    }
    free(line);
    fclose(f);
    ESP_LOGI(TAG, "screenshot %s", path);
}

static void script_timer(lv_timer_t *t)
{
    const uint32_t now = lv_tick_get();
    if ((int32_t)(now - s_step_until) < 0) {
        return;
    }
    if (s_pressed) {  // end of a tap / hold
        s_pressed = false;
        s_step_until = now + 50;
        return;
    }
    while (s_script && *s_script) {
        char *cmd = s_script;
        char *end = strchr(cmd, ';');
        if (end) {
            *end = '\0';
            s_script = end + 1;
        } else {
            s_script = NULL;
        }
        while (*cmd == ' ') {
            cmd++;
        }
        char arg[MAX_PATH];
        int x, y, ms;
        if (sscanf(cmd, "wait %d", &ms) == 1) {
            s_step_until = now + (uint32_t)ms;
            return;
        }
        if (sscanf(cmd, "tap %d %d", &x, &y) == 2) {
            s_point = (lv_point_t){ x, y };
            s_pressed = true;
            s_step_until = now + 80;
            ESP_LOGI(TAG, "script: tap %d,%d", x, y);
            return;
        }
        if (sscanf(cmd, "hold %d %d %d", &x, &y, &ms) == 3) {
            s_point = (lv_point_t){ x, y };
            s_pressed = true;
            s_step_until = now + (uint32_t)ms;
            ESP_LOGI(TAG, "script: hold %d,%d for %d ms", x, y, ms);
            return;
        }
        if (sscanf(cmd, "resize %d %d", &x, &y) == 2) {  // like dragging the window edge
            SDL_SetWindowSize(lv_sdl_window_get_window(s_disp), x, y);
            s_step_until = now + 300;
            return;
        }
        if (strncmp(cmd, "shot ", 5) == 0 && sscanf(cmd + 5, "%259s", arg) == 1) {
            screenshot(s_disp, arg);
            continue;
        }
        if (sscanf(cmd, "shotc %259s", arg) == 1) {  // the control window
            screenshot(sim_controls_display(), arg);
            continue;
        }
        if (strncmp(cmd, "quit", 4) == 0) {
            ESP_LOGI(TAG, "script: quit");
            exit(0);
        }
        if (*cmd) {
            ESP_LOGW(TAG, "script: unknown command \"%s\"", cmd);
        }
    }
    lv_timer_delete(t);
}

// ---------------------------------------------------------------------------
// Window: the UI always stays 720x1280; the window shows it scaled (LVGL's zoom). Resizing
// the window changes the scale and snaps the window back to the 9:16 ratio. LVGL's own
// handling of a resize would change the display resolution instead, so the event is taken
// out of the queue before LVGL sees it.
// ---------------------------------------------------------------------------

#define MIN_ZOOM 0.25f

static SDL_Window *s_win;
static int s_border_top = 32, s_border_bottom = 8;  // title bar etc., refined once known
static volatile int s_resize_w, s_resize_h;         // pending resize (0 = none)
static int s_win_w, s_win_h;                        // window size as last set here

static SDL_Rect usable_bounds(void)
{
    SDL_Rect r = { 0, 0, DISP_W, DISP_H + 80 };
    const int idx = SDL_GetWindowDisplayIndex(s_win);
    if (idx < 0 || SDL_GetDisplayUsableBounds(idx, &r) != 0) {
        ESP_LOGW(TAG, "screen size unknown: %s", SDL_GetError());
    }
    int top, left, bottom, right;
    if (SDL_GetWindowBordersSize(s_win, &top, &left, &bottom, &right) == 0 && top > 0) {
        s_border_top = top;
        s_border_bottom = bottom;
    }
    return r;
}

static float max_zoom(const SDL_Rect *screen)
{
    const float z = (float)(screen->h - s_border_top - s_border_bottom) / DISP_H;
    return z < MIN_ZOOM ? MIN_ZOOM : z;
}

// New scale, same 720x1280 display. Not lv_sdl_window_set_zoom(): that sends
// LV_EVENT_RESOLUTION_CHANGED, whose handler reallocates the framebuffer while the SDL backend
// keeps drawing from the old one (LVGL 9.5, use-after-free). The texture is stretched over the
// window anyway, so only the zoom (also used for the mouse coordinates) and the size change.
static void set_zoom(float zoom)
{
    ((lv_sdl_window_t *)lv_display_get_driver_data(s_disp))->zoom = zoom;
    SDL_SetWindowSize(s_win, (int)(DISP_W * zoom), (int)(DISP_H * zoom));
}

static volatile bool s_toggle_controls;

static int SDLCALL resize_filter(void *user, SDL_Event *e)
{
    // Closing the simulator window ends the program; closing the control window only hides
    // it (LVGL would delete its display), F2 brings it back.
    if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_CLOSE) {
        if (e->window.windowID == SDL_GetWindowID(s_win)) {
            exit(0);
        }
        if (sim_controls_is_window(e->window.windowID)) {
            s_toggle_controls = true;
            return 0;
        }
    }
    if (e->type == SDL_KEYDOWN && e->key.keysym.sym == SDLK_F2 && !e->key.repeat) {
        s_toggle_controls = true;
        return 0;
    }
    // RESIZED comes from dragging the edge, SIZE_CHANGED also from SDL_SetWindowSize (--script).
    // RESIZED is dropped: LVGL would change the display resolution. SIZE_CHANGED must go on:
    // SDL's renderer rebuilds its back buffer on it (dropped, the window stays white); LVGL
    // ignores it.
    if (e->type == SDL_WINDOWEVENT && e->window.windowID == SDL_GetWindowID(s_win)) {
        if (e->window.event == SDL_WINDOWEVENT_RESIZED || e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
            s_resize_w = e->window.data1;
            s_resize_h = e->window.data2;
            return e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED;
        }
    }
    return 1;
}

static void window_setup(float zoom)
{
    s_win = lv_sdl_window_get_window(s_disp);
    const SDL_Rect r = usable_bounds();
    if (zoom <= 0) {
        zoom = max_zoom(&r) < 1.0f ? max_zoom(&r) : 1.0f;  // as large as fits, at most 1:1
    }
    const int w = (int)(DISP_W * zoom), h = (int)(DISP_H * zoom);
    s_win_w = w;
    s_win_h = h;
    set_zoom(zoom);
    const int avail_h = r.h - s_border_top - s_border_bottom;
    SDL_SetWindowPosition(s_win, r.x + (r.w - w) / 2, r.y + s_border_top + (avail_h > h ? (avail_h - h) / 2 : 0));
    SDL_SetWindowResizable(s_win, SDL_TRUE);
    SDL_SetWindowMinimumSize(s_win, (int)(DISP_W * MIN_ZOOM), (int)(DISP_H * MIN_ZOOM));
    SDL_SetEventFilter(resize_filter, NULL);
    ESP_LOGI(TAG, "screen %dx%d usable, window %dx%d (zoom %.2f, resizable): click = tap, hold = long press", r.w,
             r.h, w, h, zoom);
}

// After a resize: the new scale follows the edge that moved the most; the window then gets
// exactly the 9:16 size for it and stays on the screen.
static void window_apply_resize(void)
{
    const int nw = s_resize_w, nh = s_resize_h;
    if (nw == 0) {
        return;
    }
    s_resize_w = s_resize_h = 0;
    if (nw == s_win_w && nh == s_win_h) {
        return;  // the size set below coming back as an event
    }
    // The edge that was dragged; both (corner): the larger relative change.
    const float zw = (float)nw / DISP_W, zh = (float)nh / DISP_H;
    float zoom;
    if (nh == s_win_h) {
        zoom = zw;
    } else if (nw == s_win_w) {
        zoom = zh;
    } else {
        zoom = fabsf((float)nw / s_win_w - 1) >= fabsf((float)nh / s_win_h - 1) ? zw : zh;
    }
    const SDL_Rect r = usable_bounds();
    const float zmax = max_zoom(&r);
    zoom = zoom < MIN_ZOOM ? MIN_ZOOM : zoom > zmax ? zmax : zoom;
    const int w = (int)(DISP_W * zoom), h = (int)(DISP_H * zoom);
    s_win_w = w;
    s_win_h = h;
    set_zoom(zoom);
    int x, y;
    SDL_GetWindowPosition(s_win, &x, &y);
    const int min_y = r.y + s_border_top, max_y = r.y + r.h - s_border_bottom - h;
    y = y > max_y ? max_y : y;
    y = y < min_y ? min_y : y;
    SDL_SetWindowPosition(s_win, x, y);
    ESP_LOGI(TAG, "window %dx%d (zoom %.2f)", w, h, zoom);
}

// ---------------------------------------------------------------------------

static uint32_t tick_ms(void)
{
    return (uint32_t)GetTickCount64();
}

static void default_nvs_path(char *out, size_t size)
{
    char exe[MAX_PATH - 16];
    const DWORD n = GetModuleFileNameA(NULL, exe, sizeof(exe));
    char *slash = n ? strrchr(exe, '\\') : NULL;
    if (slash) {
        slash[1] = '\0';
        snprintf(out, size, "%ssim_nvs.txt", exe);
    } else {
        snprintf(out, size, "sim_nvs.txt");
    }
}

int main(int argc, char **argv)
{
    float zoom = 0;
    bool controls = true;
    char nvs_path[MAX_PATH];
    default_nvs_path(nvs_path, sizeof(nvs_path));

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const bool has_val = i + 1 < argc;
        if (strcmp(a, "--fixtures") == 0) {
            g_sim.fixtures = has_val && strncmp(argv[i + 1], "--", 2) != 0 ? argv[++i] : SIM_DEFAULT_FIXTURES;
        } else if (strcmp(a, "--mock") == 0) {
            for (int m = 0; m < SIM_MOCK_COUNT; m++) {
                g_sim.mock[m] = true;
            }
        } else if (strcmp(a, "--no-controls") == 0) {
            controls = false;
        } else if (strcmp(a, "--wifi") == 0 && has_val) {
            const char *v = argv[++i];
            g_sim.wifi = strcmp(v, "off") == 0          ? NET_STATE_UNCONFIGURED
                         : strcmp(v, "connecting") == 0 ? NET_STATE_CONNECTING
                                                        : NET_STATE_CONNECTED;
        } else if (strcmp(a, "--lux") == 0 && has_val) {
            g_sim.lux = (float)atof(argv[++i]);
        } else if (strcmp(a, "--no-light-sensor") == 0) {
            g_sim.lux = -1;
        } else if (strcmp(a, "--zoom") == 0 && has_val) {
            zoom = (float)atof(argv[++i]);
        } else if (strcmp(a, "--nvs") == 0 && has_val) {
            snprintf(nvs_path, sizeof(nvs_path), "%s", argv[++i]);
        } else if (strcmp(a, "--script") == 0 && has_val) {
            s_script = _strdup(argv[++i]);
        } else if (strcmp(a, "--verbose") == 0) {
            g_sim.verbose = true;
        } else {
            usage();
            return strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0 ? 0 : 2;
        }
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);  // umlauts in the log
    timeBeginPeriod(1);
    ESP_LOGI(TAG, "%s, data: %s%s", ota_running_version(), g_sim.fixtures ? g_sim.fixtures : "live",
             g_sim.mock[0] ? ", all mock data on" : "");

    sim_nvs_init(nvs_path);

    SDL_SetMainReady();
    lv_init();
    lv_tick_set_cb(tick_ms);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");  // smooth text when scaled down
    s_disp = lv_sdl_window_create(DISP_W, DISP_H);
    if (s_disp == NULL) {
        fprintf(stderr, "could not open the SDL window\n");
        return 1;
    }
    window_setup(zoom);
    lv_sdl_window_set_title(s_disp, "esp-intercom simulator");
    lv_sdl_mouse_create();
    if (s_script) {
        lv_indev_t *indev = lv_indev_create();
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(indev, script_read);
        lv_timer_create(script_timer, 10, NULL);
    }

    // Same order as app_main() after the display has started.
    ui_init();
    net_start();
    transit_start();
    ha_mqtt_start(ui_ha_callbacks(), ambient_present());
    ota_start();

    int x, y;
    SDL_GetWindowPosition(s_win, &x, &y);
    sim_controls_create(x, y, s_win_w, s_win_h);
    if (!controls) {
        sim_controls_toggle();  // hidden
    }

    for (;;) {
        bsp_display_lock(0);
        uint32_t ms = lv_timer_handler();
        window_apply_resize();
        if (s_toggle_controls) {
            s_toggle_controls = false;
            sim_controls_toggle();
        }
        bsp_display_unlock();
        Sleep(ms == LV_NO_TIMER_READY || ms > 10 ? 10 : (ms ? ms : 1));
    }
}
