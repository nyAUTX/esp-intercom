// Stand-ins for the board components the UI talks to: display lock/brightness (BSP), Wi-Fi
// (net), updates (ota), Home Assistant (ha_mqtt), door opener/buzzer (fermax_io) and the light
// sensor (ambient). Actions are logged to the console instead.
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "ambient.h"
#include "bsp/display.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fermax_io.h"
#include "ha_mqtt.h"
#include "lwip/ip4_addr.h"
#include "net.h"
#include "ota.h"
#include "sim.h"

// ---------------------------------------------------------------------------
// BSP
// ---------------------------------------------------------------------------

static CRITICAL_SECTION s_lvgl_lock;
static INIT_ONCE s_lvgl_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK lvgl_lock_init(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    InitializeCriticalSection(&s_lvgl_lock);
    return TRUE;
}

bool bsp_display_lock(uint32_t timeout_ms)
{
    (void)timeout_ms;
    InitOnceExecuteOnce(&s_lvgl_once, lvgl_lock_init, NULL, NULL);
    EnterCriticalSection(&s_lvgl_lock);  // recursive, like the BSP's lock
    return true;
}

void bsp_display_unlock(void)
{
    LeaveCriticalSection(&s_lvgl_lock);
}

static int s_brightness = -1;

esp_err_t bsp_display_brightness_set(int pct)
{
    if (pct != s_brightness) {
        ESP_LOGI("bsp", "backlight %d %%", pct);
        s_brightness = pct;
    }
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Wi-Fi
// ---------------------------------------------------------------------------

static char s_ssid[33] = "Simulator";
static int64_t s_scan_started;  // us, 0 = no scan
static const net_ap_t SCAN_RESULT[] = {
    { "Simulator", -48, true },
    { "Nachbar-WLAN", -67, true },
    { "Praterstern Free WiFi", -79, false },
};

esp_err_t net_start(void)
{
    ESP_LOGI("net", "simulated Wi-Fi: %s",
             g_sim.wifi == NET_STATE_CONNECTED ? "connected" : g_sim.wifi == NET_STATE_CONNECTING ? "connecting" : "not configured");
    return ESP_OK;
}

net_status_t net_get_status(void)
{
    net_status_t st = { .state = g_sim.wifi };
    if (g_sim.wifi == NET_STATE_CONNECTED) {
        st.ip = 192u | (168u << 8) | (1u << 16) | (50u << 24);  // 192.168.1.50, network byte order
    }
    return st;
}

bool net_get_rssi(int *rssi)
{
    *rssi = -52;
    return g_sim.wifi == NET_STATE_CONNECTED;
}

bool net_time_synced(void)
{
    // The PC clock is right; on the board SNTP sets it once Wi-Fi is up, and it stays set.
    static bool synced;
    synced |= g_sim.wifi == NET_STATE_CONNECTED;
    return synced;
}

void net_get_ssid(char *out, size_t out_size)
{
    strlcpy(out, g_sim.wifi == NET_STATE_UNCONFIGURED ? "" : s_ssid, out_size);
}

esp_err_t net_set_credentials(const char *ssid, const char *password)
{
    ESP_LOGI("net", "new Wi-Fi credentials: SSID \"%s\", password of %u characters (not used)", ssid,
             (unsigned)strlen(password));
    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    g_sim.wifi = ssid[0] ? NET_STATE_CONNECTED : NET_STATE_UNCONFIGURED;
    return ESP_OK;
}

esp_err_t net_scan_start(void)
{
    s_scan_started = esp_timer_get_time();
    return ESP_OK;
}

net_scan_state_t net_scan_get(net_ap_t *out, int max, int *count)
{
    if (s_scan_started == 0) {
        return NET_SCAN_IDLE;
    }
    if (esp_timer_get_time() - s_scan_started < 1500000) {
        return NET_SCAN_RUNNING;
    }
    const int n = (int)(sizeof(SCAN_RESULT) / sizeof(SCAN_RESULT[0]));
    if (out && count) {
        *count = n < max ? n : max;
        memcpy(out, SCAN_RESULT, (size_t)*count * sizeof(*out));
    }
    return NET_SCAN_DONE;
}

bool net_reason_is_auth_failure(uint8_t reason)
{
    return reason == 15 || reason == 202 || reason == 204;
}

char *ip4addr_ntoa_r(const ip4_addr_t *addr, char *buf, int buflen)
{
    const uint32_t a = addr->addr;
    snprintf(buf, (size_t)buflen, "%u.%u.%u.%u", a & 0xff, (a >> 8) & 0xff, (a >> 16) & 0xff, a >> 24);
    return buf;
}

// ---------------------------------------------------------------------------
// OTA: never downloads anything in the simulator.
// ---------------------------------------------------------------------------

static ota_status_t s_ota = { .state = OTA_STATE_IDLE };
static bool s_ota_auto = true;

void ota_start(void) {}

void ota_check_now(bool install)
{
    ESP_LOGI("ota", "update check requested (install=%d): simulator, nothing to do", install);
    s_ota.state = OTA_STATE_UP_TO_DATE;
    strlcpy(s_ota.latest, SIM_VERSION, sizeof(s_ota.latest));
}

ota_status_t ota_get_status(void)
{
    return s_ota;
}

bool ota_auto_enabled(void)
{
    return s_ota_auto;
}

void ota_set_auto(bool on)
{
    ESP_LOGI("ota", "automatic updates %s", on ? "on" : "off");
    s_ota_auto = on;
}

const char *ota_running_version(void)
{
    return SIM_VERSION " (Simulator)";
}

// ---------------------------------------------------------------------------
// Home Assistant: "connected", commands only logged.
// ---------------------------------------------------------------------------

static char s_broker[128] = "mqtt://simulator";
static char s_user[48] = "";

esp_err_t ha_mqtt_start(const ha_callbacks_t *cb, bool has_light_sensor)
{
    (void)cb, (void)has_light_sensor;
    return ESP_OK;
}

ha_state_t ha_mqtt_state(void)
{
    if (!s_broker[0]) {
        return HA_STATE_DISABLED;
    }
    return g_sim.ha_connected && g_sim.wifi == NET_STATE_CONNECTED ? HA_STATE_CONNECTED : HA_STATE_CONNECTING;
}

const char *ha_mqtt_broker(void) { return s_broker; }
const char *ha_mqtt_user(void) { return s_user; }

esp_err_t ha_mqtt_configure(const char *uri, const char *user, const char *password)
{
    ESP_LOGI("ha", "broker \"%s\", user \"%s\"%s", uri, user, password ? ", new password" : "");
    strlcpy(s_broker, uri, sizeof(s_broker));
    strlcpy(s_user, user, sizeof(s_user));
    return ESP_OK;
}

void ha_mqtt_report_bell(bool on) { ESP_LOGI("ha", "report: bell button %s", on ? "on" : "off"); }
void ha_mqtt_report_buzzer(bool on) { ESP_LOGI("ha", "report: buzzer %s", on ? "on" : "off"); }
void ha_mqtt_report_doorbell(bool on) { ESP_LOGI("ha", "report: Zigbee doorbell %s", on ? "on" : "off"); }
void ha_mqtt_report_brightness(int pct) { ESP_LOGI("ha", "report: brightness %d %%", pct); }
void ha_mqtt_report_auto_brightness(bool on) { ESP_LOGI("ha", "report: automatic brightness %s", on ? "on" : "off"); }
void ha_mqtt_report_label(int i, const char *text) { ESP_LOGI("ha", "report: button %d label \"%s\"", i + 1, text); }
void ha_mqtt_report_icon(int i, const char *icon) { ESP_LOGI("ha", "report: button %d icon \"%s\"", i + 1, icon); }
void ha_mqtt_report_icon_off(int i, const char *icon) { ESP_LOGI("ha", "report: button %d icon (off) \"%s\"", i + 1, icon); }
void ha_mqtt_report_button_state(int i, ha_button_state_t state) { ESP_LOGI("ha", "report: button %d state %s", i + 1, ha_button_state_payload(state)); }
void ha_mqtt_report_lux(float lux) { (void)lux; }
void ha_mqtt_report_temperature(float celsius) { (void)celsius; }
void ha_mqtt_report_rssi(int dbm) { (void)dbm; }
void ha_mqtt_button_pressed(int i) { ESP_LOGI("ha", "button %d pressed (device trigger)", i + 1); }

// ---------------------------------------------------------------------------
// Intercom outputs
// ---------------------------------------------------------------------------

esp_err_t fermax_io_init(void) { return ESP_OK; }

esp_err_t fermax_io_door_pulse(uint32_t ms)
{
    ESP_LOGI("fermax", "DOOR OPENER pulse (%u ms)", (unsigned)(ms ? ms : CONFIG_FERMAX_DOOR_PULSE_DEFAULT_MS));
    return ESP_OK;
}

void fermax_io_set_buzzer_mute(bool mute) { ESP_LOGI("fermax", "buzzer %s", mute ? "muted" : "on"); }

static bool s_relay_no;

void fermax_io_load_relay_type(void) {}
bool fermax_io_buzzer_normally_open(void) { return s_relay_no; }

void fermax_io_set_buzzer_normally_open(bool normally_open)
{
    ESP_LOGI("fermax", "buzzer relay: normally %s", normally_open ? "open" : "closed");
    s_relay_no = normally_open;
}

// ---------------------------------------------------------------------------
// Light sensor (brightness curve itself: the real ambient_calc.c)
// ---------------------------------------------------------------------------

esp_err_t ambient_start(i2c_master_bus_handle_t bus)
{
    (void)bus;
    return ambient_present() ? ESP_OK : ESP_ERR_NOT_FOUND;
}

bool ambient_present(void) { return g_sim.lux >= 0; }
float ambient_lux(void) { return g_sim.lux; }

bool ambient_chip_temp(float *celsius)
{
    *celsius = 41.5f;
    return true;
}
