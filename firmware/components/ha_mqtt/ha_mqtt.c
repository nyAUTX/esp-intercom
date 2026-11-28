#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "ha_mqtt.h"

static const char *TAG = "ha_mqtt";

#define DISCOVERY_PREFIX "homeassistant"
#define JSON_MAX         1024

static esp_mqtt_client_handle_t s_client;
static const ha_callbacks_t *s_cb;
static bool s_has_sensor;
static volatile ha_state_t s_state = HA_STATE_DISABLED;

static char s_uri[96];
static char s_user[48];
static char s_pass[64];
static char s_id[24];        // "intercom_a1b2c3"
static char s_base[48];      // "esp-intercom/intercom_a1b2c3"
static char s_dev[256];      // device block for discovery payloads

// Cached state, re-sent after every (re)connect.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool bell_known, bell;
    bool brightness_known;
    int brightness;
    bool auto_known, auto_on;
    bool label_known[HA_BUTTON_COUNT];
    char label[HA_BUTTON_COUNT][HA_LABEL_MAX + 1];
    float lux;
    float lux_sent;
    int64_t lux_sent_us;
} s_cache = { .lux = -1, .lux_sent = -1 };

// --------------------------------------------------------------------------
// Helpers
// --------------------------------------------------------------------------

static bool connected(void)
{
    return s_client && s_state == HA_STATE_CONNECTED;
}

static void publish(const char *topic, const char *payload, bool retain)
{
    if (s_client) {
        // enqueue: non-blocking, safe from the LVGL task; sent by the MQTT task.
        esp_mqtt_client_enqueue(s_client, topic, payload, 0, 1, retain, true);
    }
}

static void publish_sub(const char *sub, const char *payload, bool retain)
{
    char topic[96];
    snprintf(topic, sizeof(topic), "%s/%s", s_base, sub);
    publish(topic, payload, retain);
}

/** Entity discovery config. fields = component-specific JSON members (no braces). */
static void announce(const char *component, const char *object, const char *fields)
{
    char topic[128];
    snprintf(topic, sizeof(topic), DISCOVERY_PREFIX "/%s/%s/%s/config", component, s_id, object);
    char *json = malloc(JSON_MAX);
    if (json == NULL) {
        return;
    }
    snprintf(json, JSON_MAX, "{%s,\"uniq_id\":\"%s_%s\",\"obj_id\":\"%s_%s\",\"avty_t\":\"%s/status\",%s}",
             fields, s_id, object, s_id, object, s_base, s_dev);
    publish(topic, json, true);
    free(json);
}

static void unannounce(const char *component, const char *object)
{
    char topic[128];
    snprintf(topic, sizeof(topic), DISCOVERY_PREFIX "/%s/%s/%s/config", component, s_id, object);
    publish(topic, "", true);  // empty retained config removes the entity
}

static void announce_all(void)
{
    char f[512];

#if CONFIG_HA_MQTT_DOOR_ENABLE
    snprintf(f, sizeof(f), "\"name\":\"Tür öffnen\",\"cmd_t\":\"%s/door/press\",\"icon\":\"mdi:door-open\"", s_base);
    announce("button", "door", f);
#else
    unannounce("button", "door");
#endif

    snprintf(f, sizeof(f), "\"name\":\"Klingel\",\"stat_t\":\"%s/bell\",\"cmd_t\":\"%s/bell/set\",\"icon\":\"mdi:bell\"",
             s_base, s_base);
    announce("switch", "bell", f);

    snprintf(f, sizeof(f),
             "\"name\":\"Helligkeit\",\"stat_t\":\"%s/brightness\",\"cmd_t\":\"%s/brightness/set\","
             "\"min\":1,\"max\":100,\"step\":1,\"unit_of_meas\":\"%%\",\"mode\":\"slider\",\"icon\":\"mdi:brightness-6\"",
             s_base, s_base);
    announce("number", "brightness", f);

    if (s_has_sensor) {
        snprintf(f, sizeof(f),
                 "\"name\":\"Automatische Helligkeit\",\"stat_t\":\"%s/auto_brightness\","
                 "\"cmd_t\":\"%s/auto_brightness/set\",\"icon\":\"mdi:brightness-auto\"",
                 s_base, s_base);
        announce("switch", "auto_brightness", f);
        snprintf(f, sizeof(f),
                 "\"name\":\"Umgebungslicht\",\"stat_t\":\"%s/illuminance\",\"dev_cla\":\"illuminance\","
                 "\"unit_of_meas\":\"lx\",\"stat_cla\":\"measurement\"",
                 s_base);
        announce("sensor", "illuminance", f);
    } else {
        unannounce("switch", "auto_brightness");
        unannounce("sensor", "illuminance");
    }

    for (int i = 1; i <= HA_BUTTON_COUNT; i++) {
        char obj[16];
        snprintf(obj, sizeof(obj), "label_%d", i);
        snprintf(f, sizeof(f),
                 "\"name\":\"Taste %d Beschriftung\",\"stat_t\":\"%s/label/%d\",\"cmd_t\":\"%s/label/%d/set\","
                 "\"max\":%d,\"icon\":\"mdi:form-textbox\"",
                 i, s_base, i, s_base, i, HA_LABEL_MAX);
        announce("text", obj, f);

        // Device trigger: shows up in the automation editor as "Taste i gedrückt".
        char topic[128];
        snprintf(topic, sizeof(topic), DISCOVERY_PREFIX "/device_automation/%s/button_%d/config", s_id, i);
        char *json = malloc(JSON_MAX);
        if (json) {
            snprintf(json, JSON_MAX,
                     "{\"atype\":\"trigger\",\"t\":\"%s/button/%d\",\"type\":\"button_short_press\","
                     "\"stype\":\"button_%d\",\"pl\":\"press\",%s}",
                     s_base, i, i, s_dev);
            publish(topic, json, true);
            free(json);
        }
    }
}

static void publish_states(void)
{
    portENTER_CRITICAL(&s_lock);
    typeof(s_cache) c = s_cache;
    portEXIT_CRITICAL(&s_lock);

    publish_sub("status", "online", true);
    if (c.bell_known) {
        publish_sub("bell", c.bell ? "ON" : "OFF", true);
    }
    if (c.brightness_known) {
        char v[8];
        snprintf(v, sizeof(v), "%d", c.brightness);
        publish_sub("brightness", v, true);
    }
    if (s_has_sensor && c.auto_known) {
        publish_sub("auto_brightness", c.auto_on ? "ON" : "OFF", true);
    }
    for (int i = 0; i < HA_BUTTON_COUNT; i++) {
        if (c.label_known[i]) {
            char sub[16];
            snprintf(sub, sizeof(sub), "label/%d", i + 1);
            publish_sub(sub, c.label[i], true);
        }
    }
    if (s_has_sensor && c.lux >= 0) {
        char v[16];
        snprintf(v, sizeof(v), "%.1f", c.lux);
        publish_sub("illuminance", v, false);
    }
}

static void subscribe_all(void)
{
    const char *subs[] = { "door/press", "bell/set", "brightness/set", "auto_brightness/set", "label/+/set" };
    for (size_t i = 0; i < sizeof(subs) / sizeof(subs[0]); i++) {
        char topic[96];
        snprintf(topic, sizeof(topic), "%s/%s", s_base, subs[i]);
        esp_mqtt_client_subscribe(s_client, topic, 1);
    }
    esp_mqtt_client_subscribe(s_client, DISCOVERY_PREFIX "/status", 1);  // HA restarts -> re-announce
}

static bool is_on(const char *payload)
{
    return strcasecmp(payload, "ON") == 0 || strcmp(payload, "1") == 0 || strcasecmp(payload, "true") == 0;
}

static void handle_message(const char *topic, const char *payload)
{
    const size_t blen = strlen(s_base);
    if (strcmp(topic, DISCOVERY_PREFIX "/status") == 0) {
        if (strcmp(payload, "online") == 0) {
            ESP_LOGI(TAG, "Home Assistant (re)started: announcing again");
            announce_all();
            publish_states();
        }
        return;
    }
    if (strncmp(topic, s_base, blen) != 0 || topic[blen] != '/' || s_cb == NULL) {
        return;
    }
    const char *sub = topic + blen + 1;

    if (strcmp(sub, "door/press") == 0) {
#if CONFIG_HA_MQTT_DOOR_ENABLE
        ESP_LOGI(TAG, "door open requested by Home Assistant");
        if (s_cb->door_open) {
            s_cb->door_open();
        }
#endif
    } else if (strcmp(sub, "bell/set") == 0) {
        if (s_cb->bell_set) {
            s_cb->bell_set(is_on(payload));
        }
    } else if (strcmp(sub, "brightness/set") == 0) {
        const int pct = atoi(payload);
        if (pct >= 1 && pct <= 100 && s_cb->brightness_set) {
            s_cb->brightness_set(pct);
        }
    } else if (strcmp(sub, "auto_brightness/set") == 0) {
        if (s_cb->auto_brightness_set) {
            s_cb->auto_brightness_set(is_on(payload));
        }
    } else if (strncmp(sub, "label/", 6) == 0) {
        const int n = atoi(sub + 6);
        if (n >= 1 && n <= HA_BUTTON_COUNT && strstr(sub, "/set") && s_cb->label_set) {
            char text[HA_LABEL_MAX + 1];
            strlcpy(text, payload, sizeof(text));
            s_cb->label_set(n - 1, text);
        }
    }
}

static void on_mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t e = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected to %s", s_uri);
        s_state = HA_STATE_CONNECTED;
        subscribe_all();
        announce_all();
        publish_states();
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (s_state == HA_STATE_CONNECTED) {
            ESP_LOGW(TAG, "disconnected");
        }
        s_state = HA_STATE_CONNECTING;
        break;
    case MQTT_EVENT_DATA:
        if (e->current_data_offset == 0 && e->topic_len > 0 && e->data_len == e->total_data_len) {
            char topic[128];
            char payload[64];
            snprintf(topic, sizeof(topic), "%.*s", e->topic_len, e->topic);
            snprintf(payload, sizeof(payload), "%.*s", e->data_len, e->data);
            handle_message(topic, payload);
        }
        break;
    default:
        break;
    }
}

// --------------------------------------------------------------------------
// Public API
// --------------------------------------------------------------------------

static void load_setting(nvs_handle_t h, const char *key, char *out, size_t size, const char *fallback)
{
    size_t len = size;
    if (h == 0 || nvs_get_str(h, key, out, &len) != ESP_OK || out[0] == '\0') {
        strlcpy(out, fallback, size);
    }
}

esp_err_t ha_mqtt_start(const ha_callbacks_t *cb, bool has_light_sensor)
{
    s_cb = cb;
    s_has_sensor = has_light_sensor;

    // Broker: NVS (namespace "mqtt") overrides menuconfig.
    nvs_handle_t h = 0;
    if (nvs_open("mqtt", NVS_READONLY, &h) != ESP_OK) {
        h = 0;
    }
    load_setting(h, "uri", s_uri, sizeof(s_uri), CONFIG_HA_MQTT_URI);
    load_setting(h, "user", s_user, sizeof(s_user), CONFIG_HA_MQTT_USER);
    load_setting(h, "pass", s_pass, sizeof(s_pass), CONFIG_HA_MQTT_PASSWORD);
    if (h) {
        nvs_close(h);
    }
    if (s_uri[0] == '\0') {
        ESP_LOGI(TAG, "no broker configured (menuconfig: Home Assistant (MQTT)) - disabled");
        s_state = HA_STATE_DISABLED;
        return ESP_OK;
    }

    uint8_t mac[6] = { 0 };
    esp_efuse_mac_get_default(mac);
    snprintf(s_id, sizeof(s_id), "intercom_%02x%02x%02x", mac[3], mac[4], mac[5]);
    snprintf(s_base, sizeof(s_base), "esp-intercom/%s", s_id);
    snprintf(s_dev, sizeof(s_dev),
             "\"dev\":{\"ids\":[\"%s\"],\"name\":\"Intercom\",\"mf\":\"esp-intercom\","
             "\"mdl\":\"Waveshare ESP32-P4-WIFI6-Touch-LCD-5\",\"sw\":\"%s\"}",
             s_id, esp_app_get_description()->version);

    static char will_topic[64];
    snprintf(will_topic, sizeof(will_topic), "%s/status", s_base);
    const esp_mqtt_client_config_t cfg = {
        .broker.address.uri = s_uri,
        .credentials.username = s_user[0] ? s_user : NULL,
        .credentials.authentication.password = s_pass[0] ? s_pass : NULL,
        .credentials.client_id = s_id,
        .session.last_will = { .topic = will_topic, .msg = "offline", .msg_len = 7, .qos = 1, .retain = 1 },
        .session.keepalive = 30,
        .buffer.size = 1536,
        .buffer.out_size = 1536,
    };
    s_client = esp_mqtt_client_init(&cfg);
    if (s_client == NULL) {
        return ESP_FAIL;
    }
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, on_mqtt_event, NULL);
    s_state = HA_STATE_CONNECTING;
    ESP_LOGI(TAG, "connecting to %s as %s", s_uri, s_id);
    return esp_mqtt_client_start(s_client);
}

ha_state_t ha_mqtt_state(void)
{
    return s_state;
}

const char *ha_mqtt_broker(void)
{
    return s_uri;
}

void ha_mqtt_report_bell(bool on)
{
    portENTER_CRITICAL(&s_lock);
    s_cache.bell_known = true;
    s_cache.bell = on;
    portEXIT_CRITICAL(&s_lock);
    if (connected()) {
        publish_sub("bell", on ? "ON" : "OFF", true);
    }
}

void ha_mqtt_report_brightness(int pct)
{
    portENTER_CRITICAL(&s_lock);
    s_cache.brightness_known = true;
    s_cache.brightness = pct;
    portEXIT_CRITICAL(&s_lock);
    if (connected()) {
        char v[8];
        snprintf(v, sizeof(v), "%d", pct);
        publish_sub("brightness", v, true);
    }
}

void ha_mqtt_report_auto_brightness(bool on)
{
    portENTER_CRITICAL(&s_lock);
    s_cache.auto_known = true;
    s_cache.auto_on = on;
    portEXIT_CRITICAL(&s_lock);
    if (connected() && s_has_sensor) {
        publish_sub("auto_brightness", on ? "ON" : "OFF", true);
    }
}

void ha_mqtt_report_label(int index, const char *text)
{
    if (index < 0 || index >= HA_BUTTON_COUNT) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    s_cache.label_known[index] = true;
    strlcpy(s_cache.label[index], text, sizeof(s_cache.label[index]));
    portEXIT_CRITICAL(&s_lock);
    if (connected()) {
        char sub[16];
        snprintf(sub, sizeof(sub), "label/%d", index + 1);
        publish_sub(sub, text, true);
    }
}

void ha_mqtt_report_lux(float lux)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    s_cache.lux = lux;
    const float last = s_cache.lux_sent;
    const int64_t last_us = s_cache.lux_sent_us;
    portEXIT_CRITICAL(&s_lock);

    // Send on a noticeable change (>10 %, min 1 lx) at most every 5 s, else once a minute.
    const bool changed = last < 0 || fabsf(lux - last) > fmaxf(1.0f, last * 0.1f);
    const int64_t age = now - last_us;
    if (lux < 0 || !connected() || !s_has_sensor || !((changed && age > 5000000) || age > 60000000)) {
        return;
    }
    char v[16];
    snprintf(v, sizeof(v), "%.1f", lux);
    publish_sub("illuminance", v, false);
    portENTER_CRITICAL(&s_lock);
    s_cache.lux_sent = lux;
    s_cache.lux_sent_us = now;
    portEXIT_CRITICAL(&s_lock);
}

void ha_mqtt_button_pressed(int index)
{
    if (index < 0 || index >= HA_BUTTON_COUNT || !connected()) {
        return;
    }
    char sub[16];
    snprintf(sub, sizeof(sub), "button/%d", index + 1);
    publish_sub(sub, "press", false);
}
