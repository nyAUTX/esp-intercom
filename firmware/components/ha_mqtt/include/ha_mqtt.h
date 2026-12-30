#pragma once
// Home Assistant integration over MQTT (MQTT discovery).
//
// Entities: door button, bell switches (Klingel = both, Summer Gegensprechanlage = the Fermax
// buzzer, Türklingel = state for the Zigbee doorbell, mirrored by an automation), display brightness (number), automatic
// brightness (switch, with light sensor), illuminance (sensor), chip temperature and Wi-Fi
// signal (diagnostic sensors), 3 device triggers for the on-screen buttons with their labels
// and icons (text) and an optional on/off state (switch) with its own icon for "off" (text).
// Commands arrive through callbacks, which are called from the MQTT task
// (queue them to the LVGL task instead of touching LVGL there).

#include <stdbool.h>
#include "esp_err.h"
#include "ha_button.h"

#define HA_BUTTON_COUNT 3
#define HA_LABEL_MAX    16
#define HA_ICON_MAX     48   // "mdi:..." icon name

typedef struct {
    void (*door_open)(void);
    void (*bell_set)(bool on);              // bell button: buzzer and doorbell together
    void (*buzzer_set)(bool on);            // Fermax buzzer (OC2)
    void (*doorbell_set)(bool on);          // Zigbee doorbell (state only, HA switches the device)
    void (*brightness_set)(int pct);        // 0..100, manual brightness
    void (*auto_brightness_set)(bool on);
    void (*label_set)(int index, const char *text);  // index 0..HA_BUTTON_COUNT-1
    void (*icon_set)(int index, const char *icon);   // "mdi:lightbulb" or "" (no icon)
    void (*icon_off_set)(int index, const char *icon);  // shown while the state is off, "" = same icon
    void (*state_set)(int index, ha_button_state_t state);
} ha_callbacks_t;

typedef enum {
    HA_STATE_DISABLED,     // no broker configured
    HA_STATE_CONNECTING,
    HA_STATE_CONNECTED,
} ha_state_t;

/**
 * Start the MQTT client (broker from NVS, else menuconfig). Safe to call before Wi-Fi is up;
 * the client reconnects on its own. has_light_sensor decides whether the illuminance and
 * automatic-brightness entities are announced.
 */
esp_err_t ha_mqtt_start(const ha_callbacks_t *cb, bool has_light_sensor);

ha_state_t ha_mqtt_state(void);

/** Broker URI in use ("" if none). */
const char *ha_mqtt_broker(void);

/** MQTT user in use ("" if none). */
const char *ha_mqtt_user(void);

/**
 * Change the broker settings at runtime: saved in NVS (overrides menuconfig) and the client
 * is restarted in the background. uri "" disables MQTT. password NULL keeps the stored one.
 */
esp_err_t ha_mqtt_configure(const char *uri, const char *user, const char *password);

// State reports (cached and re-sent after every (re)connect / Home Assistant restart).
// Non-blocking: safe to call from the LVGL task.
void ha_mqtt_report_bell(bool on);       // bell button: buzzer or doorbell on
void ha_mqtt_report_buzzer(bool on);
void ha_mqtt_report_doorbell(bool on);
void ha_mqtt_report_brightness(int pct);
void ha_mqtt_report_auto_brightness(bool on);
void ha_mqtt_report_label(int index, const char *text);
void ha_mqtt_report_icon(int index, const char *icon);
void ha_mqtt_report_icon_off(int index, const char *icon);
void ha_mqtt_report_button_state(int index, ha_button_state_t state);
void ha_mqtt_report_lux(float lux);          // throttled internally
void ha_mqtt_report_temperature(float celsius);
void ha_mqtt_report_rssi(int dbm);

/** An on-screen button was pressed (fires the Home Assistant device trigger). */
void ha_mqtt_button_pressed(int index);
