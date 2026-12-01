// esp-intercom PC simulator: the firmware's UI and departure logic in an SDL2 window.
// The mouse is the touchscreen (click = tap, hold the button = long press).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <SDL2/SDL.h>
#include "lvgl.h"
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

sim_options_t g_sim = { .wifi = NET_STATE_CONNECTED, .lux = 150.0f };

static const char *TAG = "sim";
static lv_display_t *s_disp;

static void usage(void)
{
    printf("esp-intercom simulator\n\n"
           "  --fixtures [DIR]   recorded responses instead of live data (default: firmware/test/fixtures),\n"
           "                     shifted so they start now\n"
           "  --mock             mock disruptions (CONFIG_TRANSIT_MOCK_DISRUPTIONS)\n"
           "  --wifi STATE       connected (default) | connecting | off\n"
           "  --lux N            simulated ambient light in lux (default 150)\n"
           "  --no-light-sensor  board without the light sensor\n"
           "  --zoom F           window scale (default: fit the screen height, at most 1)\n"
           "  --nvs FILE         settings store (default: sim_nvs.txt next to the .exe)\n"
           "  --script \"CMDS\"    scripted input, ';'-separated, coordinates in display pixels (720x1280):\n"
           "                     wait MS | tap X Y | hold X Y MS | shot FILE.bmp | quit\n"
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
static void screenshot(const char *path)
{
    lv_refr_now(s_disp);
    lv_draw_buf_t *buf = lv_display_get_buf_active(s_disp);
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
        if (sscanf(cmd, "shot %259s", arg) == 1) {
            screenshot(arg);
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
    char nvs_path[MAX_PATH];
    default_nvs_path(nvs_path, sizeof(nvs_path));

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const bool has_val = i + 1 < argc;
        if (strcmp(a, "--fixtures") == 0) {
            g_sim.fixtures = has_val && strncmp(argv[i + 1], "--", 2) != 0 ? argv[++i] : SIM_DEFAULT_FIXTURES;
        } else if (strcmp(a, "--mock") == 0) {
            g_sim.mock = true;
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
             g_sim.mock ? ", mock disruptions" : "");

    sim_nvs_init(nvs_path);

    SDL_SetMainReady();
    lv_init();
    lv_tick_set_cb(tick_ms);
    s_disp = lv_sdl_window_create(DISP_W, DISP_H);
    if (s_disp == NULL) {
        fprintf(stderr, "could not open the SDL window\n");
        return 1;
    }
    if (zoom <= 0) {
        SDL_Rect r;
        zoom = 1.0f;
        if (SDL_GetDisplayUsableBounds(0, &r) == 0 && r.h - 40 < DISP_H) {
            zoom = (float)(r.h - 40) / DISP_H;
        }
    }
    lv_sdl_window_set_zoom(s_disp, zoom);
    ESP_LOGI(TAG, "window %dx%d (zoom %.2f): click = tap, hold the mouse button = long press",
             (int)(DISP_W * zoom), (int)(DISP_H * zoom), zoom);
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

    for (;;) {
        bsp_display_lock(0);
        uint32_t ms = lv_timer_handler();
        bsp_display_unlock();
        Sleep(ms == LV_NO_TIMER_READY || ms > 10 ? 10 : (ms ? ms : 1));
    }
}
