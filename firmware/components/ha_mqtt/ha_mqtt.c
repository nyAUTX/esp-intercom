#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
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
#define TOPIC_MAX        96
#define PAYLOAD_MAX      64

static esp_mqtt_client_handle_t s_client;
static SemaphoreHandle_t s_client_mutex;  // guards s_client while it is replaced (reconfigure)
static const ha_callbacks_t *s_cb;
static bool s_has_sensor;
static volatile ha_state_t s_state = HA_STATE_DISABLED;
static bool s_announced;  // discovery configs sent since this client started (MQTT task only)

static char s_uri[96];
static char s_user[48];
static char s_pass[64];
static char s_id[24];        // "intercom_a1b2c3"
static char s_base[48];      // "esp-intercom/intercom_a1b2c3"
static char s_dev[256];      // device block for discovery payloads

// Reports from other tasks (LVGL, sensors) go through this queue to a small sender task, which
// publishes them right away. (esp_mqtt_client_enqueue() would only send them on the MQTT
// task's next loop, up to a second later.) The LVGL task never blocks on the network.
typedef struct {
    char topic[TOPIC_MAX];
    char payload[PAYLOAD_MAX];
    uint8_t qos;
    bool retain;
} pub_msg_t;
static QueueHandle_t s_pub_q;

// Cached state, re-sent after every (re)connect.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool bell_known, bell;
    bool buzzer_known, buzzer;
    bool doorbell_known, doorbell;
    bool brightness_known;
    int brightness;
    bool auto_known, auto_on;
    bool label_known[HA_BUTTON_COUNT];
    char label[HA_BUTTON_COUNT][HA_LABEL_MAX + 1];
    bool icon_known[HA_BUTTON_COUNT];
    char icon[HA_BUTTON_COUNT][HA_ICON_MAX + 1];
    bool icon_off_known[HA_BUTTON_COUNT];
    char icon_off[HA_BUTTON_COUNT][HA_ICON_MAX + 1];
    bool state_known[HA_BUTTON_COUNT];
    ha_button_state_t state[HA_BUTTON_COUNT];
    float lux;
    float lux_sent;
    int64_t lux_sent_us;
    bool temp_known;
    float temp;
    bool rssi_known;
    int rssi;
} s_cache = { .lux = -1, .lux_sent = -1 };

// --------------------------------------------------------------------------
// Helpers
// --------------------------------------------------------------------------

static bool connected(void)
{
    return s_client && s_state == HA_STATE_CONNECTED;
}

// Client of the event being handled. Only used on the MQTT task, inside its event handler,
// where the client is guaranteed alive - so no s_client_mutex there. (The MQTT task holds the
// client's internal lock while dispatching events; taking s_client_mutex in the handler could
// deadlock against the sender task, which takes s_client_mutex and then that lock.)
static esp_mqtt_client_handle_t s_evt_client;

/** Publish from the MQTT event handler. */
static void publish_now(const char *topic, const char *payload, int qos, bool retain)
{
    if (s_evt_client) {
        esp_mqtt_client_publish(s_evt_client, topic, payload, 0, qos, retain);
    }
}

static void publish_sub_now(const char *sub, const char *payload, int qos, bool retain)
{
    char topic[TOPIC_MAX];
    snprintf(topic, sizeof(topic), "%s/%s", s_base, sub);
    publish_now(topic, payload, qos, retain);
}

/** Hand a state report to the sender task (non-blocking; dropped while not connected). */
static void publish_sub_async(const char *sub, const char *payload, int qos, bool retain)
{
    if (!connected() || s_pub_q == NULL) {
        return;  // cached; sent after the next connect
    }
    pub_msg_t m = { .qos = (uint8_t)qos, .retain = retain };
    snprintf(m.topic, sizeof(m.topic), "%s/%s", s_base, sub);
    strlcpy(m.payload, payload, sizeof(m.payload));
    if (xQueueSend(s_pub_q, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "send queue full, dropped %s", sub);
    }
}

static void sender_task(void *arg)
{
    pub_msg_t m;
    for (;;) {
        if (xQueueReceive(s_pub_q, &m, portMAX_DELAY) != pdTRUE || !connected()) {
            continue;
        }
        xSemaphoreTake(s_client_mutex, portMAX_DELAY);
        if (s_client) {
            esp_mqtt_client_publish(s_client, m.topic, m.payload, 0, m.qos, m.retain);
        }
        xSemaphoreGive(s_client_mutex);
    }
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
    publish_now(topic, json, 1, true);
    free(json);
}

static void unannounce(const char *component, const char *object)
{
    char topic[128];
    snprintf(topic, sizeof(topic), DISCOVERY_PREFIX "/%s/%s/%s/config", component, s_id, object);
    publish_now(topic, "", 1, true);  // empty retained config removes the entity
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

    // Klingel = the bell button on the screen: on while the buzzer or the doorbell is on,
    // switching it sets both. The other two switch them one at a time.
    snprintf(f, sizeof(f), "\"name\":\"Klingel\",\"stat_t\":\"%s/bell\",\"cmd_t\":\"%s/bell/set\",\"icon\":\"mdi:bell\"",
             s_base, s_base);
    announce("switch", "bell", f);
    snprintf(f, sizeof(f),
             "\"name\":\"Summer Gegensprechanlage\",\"stat_t\":\"%s/buzzer\",\"cmd_t\":\"%s/buzzer/set\","
             "\"icon\":\"mdi:alarm-bell\"",
             s_base, s_base);
    announce("switch", "buzzer", f);
    // Only a state here: a Home Assistant automation mirrors it to the Zigbee doorbell.
    snprintf(f, sizeof(f),
             "\"name\":\"Türklingel\",\"stat_t\":\"%s/doorbell\",\"cmd_t\":\"%s/doorbell/set\","
             "\"icon\":\"mdi:doorbell\"",
             s_base, s_base);
    announce("switch", "doorbell", f);

    snprintf(f, sizeof(f),
             "\"name\":\"Helligkeit\",\"stat_t\":\"%s/brightness\",\"cmd_t\":\"%s/brightness/set\","
             "\"min\":0,\"max\":100,\"step\":1,\"unit_of_meas\":\"%%\",\"mode\":\"slider\",\"icon\":\"mdi:brightness-6\"",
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

    // Diagnostics: the ESP32-P4's internal sensor measures the chip, not the room.
    snprintf(f, sizeof(f),
             "\"name\":\"Chip-Temperatur\",\"stat_t\":\"%s/temperature\",\"dev_cla\":\"temperature\","
             "\"unit_of_meas\":\"°C\",\"stat_cla\":\"measurement\",\"ent_cat\":\"diagnostic\"",
             s_base);
    announce("sensor", "temperature", f);
    snprintf(f, sizeof(f),
             "\"name\":\"WLAN-Signal\",\"stat_t\":\"%s/rssi\",\"dev_cla\":\"signal_strength\","
             "\"unit_of_meas\":\"dBm\",\"stat_cla\":\"measurement\",\"ent_cat\":\"diagnostic\"",
             s_base);
    announce("sensor", "rssi", f);

    for (int i = 1; i <= HA_BUTTON_COUNT; i++) {
        char obj[16];
        snprintf(obj, sizeof(obj), "label_%d", i);
        snprintf(f, sizeof(f),
                 "\"name\":\"Taste %d Beschriftung\",\"stat_t\":\"%s/label/%d\",\"cmd_t\":\"%s/label/%d/set\","
                 "\"max\":%d,\"icon\":\"mdi:form-textbox\",\"ent_cat\":\"config\"",
                 i, s_base, i, s_base, i, HA_LABEL_MAX);
        announce("text", obj, f);

        snprintf(obj, sizeof(obj), "icon_%d", i);
        snprintf(f, sizeof(f),
                 "\"name\":\"Taste %d Symbol\",\"stat_t\":\"%s/icon/%d\",\"cmd_t\":\"%s/icon/%d/set\","
                 "\"max\":%d,\"icon\":\"mdi:emoticon-outline\",\"ent_cat\":\"config\"",
                 i, s_base, i, s_base, i, HA_ICON_MAX);
        announce("text", obj, f);

        snprintf(obj, sizeof(obj), "icon_off_%d", i);
        snprintf(f, sizeof(f),
                 "\"name\":\"Taste %d Symbol (aus)\",\"stat_t\":\"%s/icon_off/%d\",\"cmd_t\":\"%s/icon_off/%d/set\","
                 "\"max\":%d,\"icon\":\"mdi:emoticon-outline\",\"ent_cat\":\"config\"",
                 i, s_base, i, s_base, i, HA_ICON_MAX);
        announce("text", obj, f);

        // Only what the tile shows: a Home Assistant automation mirrors e.g. a light to it.
        // "config", so that "turn off everything in this area" leaves it alone.
        snprintf(obj, sizeof(obj), "state_%d", i);
        snprintf(f, sizeof(f),
                 "\"name\":\"Taste %d Zustand\",\"stat_t\":\"%s/state/%d\",\"cmd_t\":\"%s/state/%d/set\","
                 "\"icon\":\"mdi:toggle-switch-outline\",\"ent_cat\":\"config\"",
                 i, s_base, i, s_base, i);
        announce("switch", obj, f);

        // Device trigger: shows up in the automation editor as "Taste i gedrückt".
        char topic[128];
        snprintf(topic, sizeof(topic), DISCOVERY_PREFIX "/device_automation/%s/button_%d/config", s_id, i);
        char *json = malloc(JSON_MAX);
        if (json) {
            snprintf(json, JSON_MAX,
                     "{\"atype\":\"trigger\",\"t\":\"%s/button/%d\",\"type\":\"button_short_press\","
                     "\"stype\":\"button_%d\",\"pl\":\"press\",%s}",
                     s_base, i, i, s_dev);
            publish_now(topic, json, 1, true);
            free(json);
        }
    }
}

static void publish_states(void)
{
    portENTER_CRITICAL(&s_lock);
    typeof(s_cache) c = s_cache;
    portEXIT_CRITICAL(&s_lock);

    publish_sub_now("status", "online", 1, true);
    if (c.bell_known) {
        publish_sub_now("bell", c.bell ? "ON" : "OFF", 1, true);
    }
    if (c.buzzer_known) {
        publish_sub_now("buzzer", c.buzzer ? "ON" : "OFF", 1, true);
    }
    if (c.doorbell_known) {
        publish_sub_now("doorbell", c.doorbell ? "ON" : "OFF", 1, true);
    }
    if (c.brightness_known) {
        char v[8];
        snprintf(v, sizeof(v), "%d", c.brightness);
        publish_sub_now("brightness", v, 1, true);
    }
    if (s_has_sensor && c.auto_known) {
        publish_sub_now("auto_brightness", c.auto_on ? "ON" : "OFF", 1, true);
    }
    for (int i = 0; i < HA_BUTTON_COUNT; i++) {
        char sub[16];
        if (c.label_known[i]) {
            snprintf(sub, sizeof(sub), "label/%d", i + 1);
            publish_sub_now(sub, c.label[i], 1, true);
        }
        if (c.icon_known[i]) {
            snprintf(sub, sizeof(sub), "icon/%d", i + 1);
            publish_sub_now(sub, c.icon[i], 1, true);
        }
        if (c.icon_off_known[i]) {
            snprintf(sub, sizeof(sub), "icon_off/%d", i + 1);
            publish_sub_now(sub, c.icon_off[i], 1, true);
        }
        if (c.state_known[i]) {
            snprintf(sub, sizeof(sub), "state/%d", i + 1);
            publish_sub_now(sub, ha_button_state_payload(c.state[i]), 1, true);
        }
    }
    char v[16];
    if (s_has_sensor && c.lux >= 0) {
        snprintf(v, sizeof(v), "%.1f", c.lux);
        publish_sub_now("illuminance", v, 0, false);
    }
    if (c.temp_known) {
        snprintf(v, sizeof(v), "%.1f", c.temp);
        publish_sub_now("temperature", v, 0, true);
    }
    if (c.rssi_known) {
        snprintf(v, sizeof(v), "%d", c.rssi);
        publish_sub_now("rssi", v, 0, true);
    }
}

static void subscribe_all(void)
{
    const char *subs[] = { "door/press", "bell/set", "buzzer/set", "doorbell/set", "brightness/set", "auto_brightness/set", "label/+/set",
                           "icon/+/set", "icon_off/+/set", "state/+/set" };
    for (size_t i = 0; i < sizeof(subs) / sizeof(subs[0]); i++) {
        char topic[TOPIC_MAX];
        snprintf(topic, sizeof(topic), "%s/%s", s_base, subs[i]);
        esp_mqtt_client_subscribe(s_evt_client, topic, 1);
    }
    esp_mqtt_client_subscribe(s_evt_client, DISCOVERY_PREFIX "/status", 1);  // HA restarts -> re-announce
}

static bool is_on(const char *payload)
{
    return strcasecmp(payload, "ON") == 0 || strcmp(payload, "1") == 0 || strcasecmp(payload, "true") == 0;
}

/** "label/2/set" -> 1 (0-based), -1 if not "<prefix><n>/set". */
static int button_index(const char *sub, const char *prefix)
{
    const size_t n = strlen(prefix);
    if (strncmp(sub, prefix, n) != 0) {
        return -1;
    }
    char *end;
    const long i = strtol(sub + n, &end, 10);
    return (i >= 1 && i <= HA_BUTTON_COUNT && strcmp(end, "/set") == 0) ? (int)i - 1 : -1;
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
    int i;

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
    } else if (strcmp(sub, "buzzer/set") == 0) {
        if (s_cb->buzzer_set) {
            s_cb->buzzer_set(is_on(payload));
        }
    } else if (strcmp(sub, "doorbell/set") == 0) {
        if (s_cb->doorbell_set) {
            s_cb->doorbell_set(is_on(payload));
        }
    } else if (strcmp(sub, "brightness/set") == 0) {
        const int pct = (int)lroundf(strtof(payload, NULL));  // HA may send "42" or "42.0"
        if (pct >= 0 && pct <= 100 && s_cb->brightness_set) {
            s_cb->brightness_set(pct);
        }
    } else if (strcmp(sub, "auto_brightness/set") == 0) {
        if (s_cb->auto_brightness_set) {
            s_cb->auto_brightness_set(is_on(payload));
        }
    } else if ((i = button_index(sub, "label/")) >= 0) {
        if (s_cb->label_set) {
            char text[HA_LABEL_MAX + 1];
            strlcpy(text, payload, sizeof(text));
            s_cb->label_set(i, text);
        }
    } else if ((i = button_index(sub, "icon/")) >= 0) {
        if (s_cb->icon_set) {
            char icon[HA_ICON_MAX + 1];
            strlcpy(icon, payload, sizeof(icon));
            s_cb->icon_set(i, icon);
        }
    } else if ((i = button_index(sub, "icon_off/")) >= 0) {
        if (s_cb->icon_off_set) {
            char icon[HA_ICON_MAX + 1];
            strlcpy(icon, payload, sizeof(icon));
            s_cb->icon_off_set(i, icon);
        }
    } else if ((i = button_index(sub, "state/")) >= 0) {
        if (s_cb->state_set) {
            s_cb->state_set(i, ha_button_state_parse(payload));
        }
    }
}

static void on_mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t e = data;
    s_evt_client = e->client;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected to %s", s_uri);
        s_state = HA_STATE_CONNECTED;
        subscribe_all();
        // Discovery configs are retained on the broker: send them once per client start (and
        // when Home Assistant restarts), not on every reconnect. That keeps reconnects small,
        // which matters on a slow Wi-Fi link.
        if (!s_announced) {
            announce_all();
            s_announced = true;
        }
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
            char payload[PAYLOAD_MAX];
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
    if (h == 0 || nvs_get_str(h, key, out, &len) != ESP_OK) {
        strlcpy(out, fallback, size);  // never set in Settings: use menuconfig
    } else if (strcmp(out, " ") == 0) {
        out[0] = '\0';                 // explicitly disabled in Settings
    }
}

static esp_err_t client_start(void)
{
    if (s_uri[0] == '\0') {
        ESP_LOGI(TAG, "no broker configured (Settings or menuconfig) - disabled");
        s_state = HA_STATE_DISABLED;
        return ESP_OK;
    }
    static char will_topic[64];
    snprintf(will_topic, sizeof(will_topic), "%s/status", s_base);
    const esp_mqtt_client_config_t cfg = {
        .broker.address.uri = s_uri,
        .credentials.username = s_user[0] ? s_user : NULL,
        .credentials.authentication.password = s_pass[0] ? s_pass : NULL,
        .credentials.client_id = s_id,
        .session.last_will = { .topic = will_topic, .msg = "offline", .msg_len = 7, .qos = 1, .retain = 1 },
        .session.keepalive = 30,
        .network.reconnect_timeout_ms = 5000,
        .buffer.size = 1536,
        .buffer.out_size = 1536,
    };
    esp_mqtt_client_handle_t client = esp_mqtt_client_init(&cfg);
    if (client == NULL) {
        ESP_LOGE(TAG, "invalid broker settings: %s", s_uri);
        s_state = HA_STATE_DISABLED;
        return ESP_FAIL;
    }
    s_announced = false;  // new broker or credentials: announce again
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, on_mqtt_event, NULL);
    xSemaphoreTake(s_client_mutex, portMAX_DELAY);
    s_client = client;
    xSemaphoreGive(s_client_mutex);
    s_state = HA_STATE_CONNECTING;
    ESP_LOGI(TAG, "connecting to %s as %s", s_uri, s_id);
    return esp_mqtt_client_start(client);
}

static void client_stop(void)
{
    // Detach first (publishers see NULL), then stop outside the mutex: stopping waits for
    // the MQTT task, which may itself be publishing from its event handler.
    xSemaphoreTake(s_client_mutex, portMAX_DELAY);
    esp_mqtt_client_handle_t old = s_client;
    s_client = NULL;
    xSemaphoreGive(s_client_mutex);
    if (old) {
        esp_mqtt_client_stop(old);
        esp_mqtt_client_destroy(old);
    }
    s_state = HA_STATE_DISABLED;  // after stopping: its disconnect event would overwrite this
}

esp_err_t ha_mqtt_start(const ha_callbacks_t *cb, bool has_light_sensor)
{
    s_cb = cb;
    s_has_sensor = has_light_sensor;
    s_client_mutex = xSemaphoreCreateMutex();
    s_pub_q = xQueueCreate(16, sizeof(pub_msg_t));
    if (s_client_mutex == NULL || s_pub_q == NULL ||
        xTaskCreate(sender_task, "mqtt_send", 4096, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    // Broker: NVS (namespace "mqtt", set in Settings) overrides menuconfig.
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

    uint8_t mac[6] = { 0 };
    esp_efuse_mac_get_default(mac);
    snprintf(s_id, sizeof(s_id), "intercom_%02x%02x%02x", mac[3], mac[4], mac[5]);
    snprintf(s_base, sizeof(s_base), "esp-intercom/%s", s_id);
    snprintf(s_dev, sizeof(s_dev),
             "\"dev\":{\"ids\":[\"%s\"],\"name\":\"Intercom\",\"mf\":\"esp-intercom\","
             "\"mdl\":\"Waveshare ESP32-P4-WIFI6-Touch-LCD-5\",\"sw\":\"%s\"}",
             s_id, esp_app_get_description()->version);

    return client_start();
}

static void restart_task(void *arg)
{
    client_stop();
    client_start();
    vTaskDelete(NULL);
}

esp_err_t ha_mqtt_configure(const char *uri, const char *user, const char *password)
{
    if (s_client_mutex == NULL || uri == NULL || user == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (strlen(uri) >= sizeof(s_uri) || strlen(user) >= sizeof(s_user) ||
        (password && strlen(password) >= sizeof(s_pass))) {
        return ESP_ERR_INVALID_SIZE;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open("mqtt", NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    // An empty stored URI must still win over menuconfig, so "disabled" sticks.
    err = nvs_set_str(h, "uri", uri[0] ? uri : " ");
    if (err == ESP_OK) {
        err = nvs_set_str(h, "user", user);
    }
    if (err == ESP_OK && password) {
        err = nvs_set_str(h, "pass", password);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        return err;
    }

    strlcpy(s_uri, uri, sizeof(s_uri));
    strlcpy(s_user, user, sizeof(s_user));
    if (password) {
        strlcpy(s_pass, password, sizeof(s_pass));
    }
    ESP_LOGI(TAG, "broker settings changed: %s", s_uri[0] ? s_uri : "(disabled)");
    s_state = s_uri[0] ? HA_STATE_CONNECTING : HA_STATE_DISABLED;
    // Restart in the background: stopping a connecting client can take seconds.
    return xTaskCreate(restart_task, "mqtt_restart", 4096, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

const char *ha_mqtt_user(void)
{
    return s_user;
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
    publish_sub_async("bell", on ? "ON" : "OFF", 1, true);
}

void ha_mqtt_report_buzzer(bool on)
{
    portENTER_CRITICAL(&s_lock);
    s_cache.buzzer_known = true;
    s_cache.buzzer = on;
    portEXIT_CRITICAL(&s_lock);
    publish_sub_async("buzzer", on ? "ON" : "OFF", 1, true);
}

void ha_mqtt_report_doorbell(bool on)
{
    portENTER_CRITICAL(&s_lock);
    s_cache.doorbell_known = true;
    s_cache.doorbell = on;
    portEXIT_CRITICAL(&s_lock);
    publish_sub_async("doorbell", on ? "ON" : "OFF", 1, true);
}

void ha_mqtt_report_brightness(int pct)
{
    portENTER_CRITICAL(&s_lock);
    s_cache.brightness_known = true;
    s_cache.brightness = pct;
    portEXIT_CRITICAL(&s_lock);
    char v[8];
    snprintf(v, sizeof(v), "%d", pct);
    publish_sub_async("brightness", v, 1, true);
}

void ha_mqtt_report_auto_brightness(bool on)
{
    portENTER_CRITICAL(&s_lock);
    s_cache.auto_known = true;
    s_cache.auto_on = on;
    portEXIT_CRITICAL(&s_lock);
    if (s_has_sensor) {
        publish_sub_async("auto_brightness", on ? "ON" : "OFF", 1, true);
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
    char sub[16];
    snprintf(sub, sizeof(sub), "label/%d", index + 1);
    publish_sub_async(sub, text, 1, true);
}

void ha_mqtt_report_icon(int index, const char *icon)
{
    if (index < 0 || index >= HA_BUTTON_COUNT) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    s_cache.icon_known[index] = true;
    strlcpy(s_cache.icon[index], icon, sizeof(s_cache.icon[index]));
    portEXIT_CRITICAL(&s_lock);
    char sub[16];
    snprintf(sub, sizeof(sub), "icon/%d", index + 1);
    publish_sub_async(sub, icon, 1, true);
}

void ha_mqtt_report_icon_off(int index, const char *icon)
{
    if (index < 0 || index >= HA_BUTTON_COUNT) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    s_cache.icon_off_known[index] = true;
    strlcpy(s_cache.icon_off[index], icon, sizeof(s_cache.icon_off[index]));
    portEXIT_CRITICAL(&s_lock);
    char sub[16];
    snprintf(sub, sizeof(sub), "icon_off/%d", index + 1);
    publish_sub_async(sub, icon, 1, true);
}

void ha_mqtt_report_button_state(int index, ha_button_state_t state)
{
    if (index < 0 || index >= HA_BUTTON_COUNT) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    s_cache.state_known[index] = true;
    s_cache.state[index] = state;
    portEXIT_CRITICAL(&s_lock);
    char sub[16];
    snprintf(sub, sizeof(sub), "state/%d", index + 1);
    publish_sub_async(sub, ha_button_state_payload(state), 1, true);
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
    publish_sub_async("illuminance", v, 0, false);
    portENTER_CRITICAL(&s_lock);
    s_cache.lux_sent = lux;
    s_cache.lux_sent_us = now;
    portEXIT_CRITICAL(&s_lock);
}

void ha_mqtt_report_temperature(float celsius)
{
    portENTER_CRITICAL(&s_lock);
    s_cache.temp_known = true;
    s_cache.temp = celsius;
    portEXIT_CRITICAL(&s_lock);
    char v[16];
    snprintf(v, sizeof(v), "%.1f", celsius);
    publish_sub_async("temperature", v, 0, true);
}

void ha_mqtt_report_rssi(int dbm)
{
    portENTER_CRITICAL(&s_lock);
    s_cache.rssi_known = true;
    s_cache.rssi = dbm;
    portEXIT_CRITICAL(&s_lock);
    char v[16];
    snprintf(v, sizeof(v), "%d", dbm);
    publish_sub_async("rssi", v, 0, true);
}

void ha_mqtt_button_pressed(int index)
{
    if (index < 0 || index >= HA_BUTTON_COUNT) {
        return;
    }
    char sub[16];
    snprintf(sub, sizeof(sub), "button/%d", index + 1);
    publish_sub_async(sub, "press", 1, false);
}
