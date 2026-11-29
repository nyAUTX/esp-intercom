#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_check.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "nvs.h"
#include "net.h"
#include "http_date.h"

static const char *TAG = "net";

#define NVS_NS        "wifi_cfg"
#define NVS_KEY_SSID  "ssid"
#define NVS_KEY_PASS  "pass"

// Getting the time on a lossy link: three NTP servers (the first that answers wins), a new
// attempt every TIME_RETRY_S while there is no time yet (SNTP itself backs off to 2.5 min),
// and after TIME_HTTP_AFTER_S connected without NTP, the Date header of an HTTPS response.
// TLS works without the time here (certificate dates are not checked).
#define NTP_SERVER_2       "time.cloudflare.com"
#define NTP_SERVER_3       "time.google.com"
#define TIME_RETRY_S       15
#define TIME_HTTP_AFTER_S  30
#define TIME_HTTP_URL      "https://www.wienerlinien.at/"  // any HTTPS server will do; one we use anyway

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static net_status_t s_status = { .state = NET_STATE_UNCONFIGURED };
static char s_ssid[33];
static volatile bool s_time_synced;
static volatile bool s_scanning;
static SemaphoreHandle_t s_scan_done;  // given by WIFI_EVENT_SCAN_DONE
static TimerHandle_t s_retry_timer;
static TimerHandle_t s_watchdog_timer;
static int64_t s_last_attempt_us;

static void wifi_connect(const char *why);
static int s_retry_count;

static net_scan_state_t s_scan_state = NET_SCAN_IDLE;
static net_ap_t s_scan_results[NET_SCAN_MAX];
static int s_scan_count;

// ---------------------------------------------------------------------------
// State helpers
// ---------------------------------------------------------------------------

static void set_status(net_state_t state, uint32_t ip)
{
    portENTER_CRITICAL(&s_lock);
    s_status.state = state;
    s_status.ip = ip;
    portEXIT_CRITICAL(&s_lock);
}

net_status_t net_get_status(void)
{
    portENTER_CRITICAL(&s_lock);
    net_status_t copy = s_status;
    portEXIT_CRITICAL(&s_lock);
    return copy;
}

bool net_time_synced(void)
{
    return s_time_synced;
}

void net_get_ssid(char *out, size_t out_size)
{
    portENTER_CRITICAL(&s_lock);
    strlcpy(out, s_ssid, out_size);
    portEXIT_CRITICAL(&s_lock);
}

static bool is_configured(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool configured = s_ssid[0] != '\0';
    portEXIT_CRITICAL(&s_lock);
    return configured;
}

bool net_reason_is_auth_failure(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_CONNECTION_FAIL:
        return true;
    default:
        return false;
    }
}

// ---------------------------------------------------------------------------
// Credentials (NVS, fallback: menuconfig)
// ---------------------------------------------------------------------------

static void load_credentials(char *ssid, size_t ssid_size, char *pass, size_t pass_size)
{
    ssid[0] = pass[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = ssid_size;
        if (nvs_get_str(h, NVS_KEY_SSID, ssid, &len) != ESP_OK) {
            ssid[0] = '\0';
        }
        len = pass_size;
        if (nvs_get_str(h, NVS_KEY_PASS, pass, &len) != ESP_OK) {
            pass[0] = '\0';
        }
        nvs_close(h);
    }
    if (ssid[0] == '\0') {  // nothing saved yet: use menuconfig values
        strlcpy(ssid, CONFIG_INTERCOM_WIFI_SSID, ssid_size);
        strlcpy(pass, CONFIG_INTERCOM_WIFI_PASSWORD, pass_size);
    }
}

static esp_err_t apply_config(const char *ssid, const char *pass)
{
    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, pass, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    return esp_wifi_set_config(WIFI_IF_STA, &wc);
}

esp_err_t net_set_credentials(const char *ssid, const char *password)
{
    const size_t slen = ssid ? strlen(ssid) : 0;
    const size_t plen = password ? strlen(password) : 0;
    if (slen == 0 || slen > 32 || (plen > 0 && plen < 8) || plen > 63) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NS, NVS_READWRITE, &h), TAG, "nvs open");
    esp_err_t err = nvs_set_str(h, NVS_KEY_SSID, ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(h, NVS_KEY_PASS, password ? password : "");
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    ESP_RETURN_ON_ERROR(err, TAG, "nvs write");

    portENTER_CRITICAL(&s_lock);
    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    s_status.last_reason = 0;
    s_status.failed_attempts = 0;
    portEXIT_CRITICAL(&s_lock);

    ESP_LOGI(TAG, "new credentials saved for \"%s\", reconnecting", ssid);
    s_retry_count = 0;
    xTimerStop(s_retry_timer, 0);
    esp_wifi_disconnect();
    ESP_RETURN_ON_ERROR(apply_config(ssid, password ? password : ""), TAG, "set config");
    set_status(NET_STATE_CONNECTING, 0);
    wifi_connect("new credentials");
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------

static void wifi_connect(const char *why)
{
    s_last_attempt_us = esp_timer_get_time();
    const esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect (%s) failed: %s", why, esp_err_to_name(err));
    }
}

// Safety net: retries normally start from a DISCONNECTED event. If a connection attempt is
// swallowed without any event (seen with the ESP32-C6 over esp_hosted), nothing would ever
// retry - so while not connected, try again after 20 s without news.
static void watchdog_cb(TimerHandle_t t)
{
    if (s_scanning || !is_configured() || net_get_status().state == NET_STATE_CONNECTED) {
        return;
    }
    if (esp_timer_get_time() - s_last_attempt_us > 20 * 1000000LL) {
        ESP_LOGW(TAG, "no Wi-Fi event for 20 s - retrying");
        esp_wifi_disconnect();
        wifi_connect("watchdog");
    }
}

static void retry_cb(TimerHandle_t t)
{
    if (!s_scanning && is_configured()) {
        wifi_connect("retry");
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        if (s_scan_done) {
            xSemaphoreGive(s_scan_done);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (is_configured()) {
            wifi_connect("start");
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        portENTER_CRITICAL(&s_lock);
        s_status.last_reason = d->reason;
        s_status.failed_attempts++;
        portEXIT_CRITICAL(&s_lock);
        if (!is_configured()) {
            set_status(NET_STATE_UNCONFIGURED, 0);
            return;
        }
        set_status(NET_STATE_CONNECTING, 0);
        if (s_scanning) {
            return;  // the scan task reconnects when it is done
        }
        // Exponential backoff: 1 s, 2 s, 4 s ... capped at 32 s.
        uint32_t delay_ms = 1000u << (s_retry_count < 5 ? s_retry_count : 5);
        s_retry_count++;
        ESP_LOGW(TAG, "disconnected (reason %d), retry in %lu ms", d->reason, (unsigned long)delay_ms);
        xTimerChangePeriod(s_retry_timer, pdMS_TO_TICKS(delay_ms), 0);  // also (re)starts it
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        // Power save off again: the coprocessor may restore its default on (re)connect.
        esp_wifi_set_ps(WIFI_PS_NONE);
        wifi_ps_type_t ps = WIFI_PS_MAX_MODEM;
        esp_wifi_get_ps(&ps);
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            ESP_LOGI(TAG, "connected, ip " IPSTR ", channel %d, RSSI %d dBm, %s, power save %s", IP2STR(&e->ip_info.ip),
                     ap.primary, ap.rssi, ap.phy_11ax ? "11ax" : ap.phy_11n ? "11n" : "11b/g",
                     ps == WIFI_PS_NONE ? "off" : "ON");
        } else {
            ESP_LOGI(TAG, "connected, ip " IPSTR, IP2STR(&e->ip_info.ip));
        }
        s_retry_count = 0;
        portENTER_CRITICAL(&s_lock);
        s_status.last_reason = 0;
        s_status.failed_attempts = 0;
        portEXIT_CRITICAL(&s_lock);
        set_status(NET_STATE_CONNECTED, e->ip_info.ip.addr);
        // SNTP was started at boot without a network and backs off after each
        // failed attempt (up to minutes). Restart it now for an immediate sync.
        if (!s_time_synced) {
            esp_sntp_restart();
        }
    }
}

static void on_time_sync(struct timeval *tv)
{
    s_time_synced = true;
    ESP_LOGI(TAG, "time synchronised (NTP)");
}

// ---------------------------------------------------------------------------
// Time fallback: HTTP Date header
// ---------------------------------------------------------------------------

static esp_err_t on_date_header(esp_http_client_event_t *e)
{
    int64_t utc;
    if (e->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(e->header_key, "Date") == 0 && !s_time_synced &&
        http_date_parse(e->header_value, &utc)) {
        const struct timeval tv = { .tv_sec = (time_t)utc };
        settimeofday(&tv, NULL);
        s_time_synced = true;
        ESP_LOGW(TAG, "time from the HTTP Date header of %s (NTP not reachable; refines later)", TIME_HTTP_URL);
    }
    return ESP_OK;
}

static void time_from_http(void)
{
    esp_http_client_config_t cfg = {
        .url = TIME_HTTP_URL,
        .method = HTTP_METHOD_HEAD,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
        .event_handler = on_date_header,
        .disable_auto_redirect = true,  // the first response already has a Date header
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client) {
        esp_err_t err = esp_http_client_perform(client);
        if (err != ESP_OK && !s_time_synced) {
            ESP_LOGW(TAG, "time from HTTP failed: %s", esp_err_to_name(err));
        }
        esp_http_client_cleanup(client);
    }
}

// Runs until the clock is set once, then ends (the time survives software restarts and
// Wi-Fi reconnects; SNTP keeps it right from then on).
static void time_task(void *arg)
{
    int64_t connected_since = 0;
    while (!s_time_synced) {
        vTaskDelay(pdMS_TO_TICKS(TIME_RETRY_S * 1000));
        if (s_time_synced) {
            break;
        }
        if (net_get_status().state != NET_STATE_CONNECTED) {
            connected_since = 0;
            continue;
        }
        const int64_t now_s = esp_timer_get_time() / 1000000;
        if (connected_since == 0) {
            connected_since = now_s;
        }
        esp_sntp_restart();  // next NTP attempt right away instead of after the back-off
        if (now_s - connected_since >= TIME_HTTP_AFTER_S) {
            time_from_http();
        }
    }
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Scan
// ---------------------------------------------------------------------------

static int cmp_rssi(const void *a, const void *b)
{
    return ((const net_ap_t *)b)->rssi - ((const net_ap_t *)a)->rssi;
}

static void scan_task(void *arg)
{
    xTimerStop(s_retry_timer, 0);
    if (net_get_status().state != NET_STATE_CONNECTED) {
        esp_wifi_disconnect();  // a pending connect attempt blocks scanning
    }

    // Non-blocking scan, waited for with a timeout: a blocking scan that never returned (the
    // coprocessor not answering) used to leave s_scanning set for good - no list in Settings
    // and no more Wi-Fi reconnects, since those are skipped while scanning.
    wifi_scan_config_t sc = { .show_hidden = true };  // hidden ones only for the log
    xSemaphoreTake(s_scan_done, 0);                    // drop a stale event
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 3 && err != ESP_OK; i++) {
        err = esp_wifi_scan_start(&sc, false);
        if (err != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
    if (err == ESP_OK && xSemaphoreTake(s_scan_done, pdMS_TO_TICKS(10000)) != pdTRUE) {
        ESP_LOGW(TAG, "scan did not finish within 10 s");
        esp_wifi_scan_stop();
        err = ESP_ERR_TIMEOUT;
    }

    net_ap_t results[NET_SCAN_MAX];
    int count = 0;
    if (err == ESP_OK) {
        // Ask for the real count first: over esp_hosted, get_ap_records() leaves n unchanged
        // and the rest of the array empty.
        uint16_t found = 0;
        esp_wifi_scan_get_ap_num(&found);
        uint16_t n = found < 32 ? found : 32;
        wifi_ap_record_t *recs = calloc(n ? n : 1, sizeof(*recs));
        if (recs && esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) {
            for (int i = 0; i < n; i++) {
                const char *ssid = (const char *)recs[i].ssid;
                if (recs[i].primary == 0) {
                    continue;  // empty record
                }
                // Every access point with its channel: shows crowded 2.4 GHz channels.
                ESP_LOGI(TAG, "  ch %2d  %4d dBm  " MACSTR "  %s", recs[i].primary, recs[i].rssi,
                         MAC2STR(recs[i].bssid), ssid[0] ? ssid : "(hidden)");
                if (ssid[0] == '\0') {
                    continue;
                }
                int dup = -1;
                for (int j = 0; j < count; j++) {
                    if (strcmp(results[j].ssid, ssid) == 0) {
                        dup = j;
                    }
                }
                if (dup >= 0) {  // same SSID from several access points: keep the strongest
                    if (recs[i].rssi > results[dup].rssi) {
                        results[dup].rssi = recs[i].rssi;
                    }
                    continue;
                }
                if (count < NET_SCAN_MAX) {
                    strlcpy(results[count].ssid, ssid, sizeof(results[count].ssid));
                    results[count].rssi = recs[i].rssi;
                    results[count].secure = recs[i].authmode != WIFI_AUTH_OPEN;
                    count++;
                }
            }
            qsort(results, count, sizeof(results[0]), cmp_rssi);
        } else {
            err = ESP_FAIL;
        }
        free(recs);
    }

    portENTER_CRITICAL(&s_lock);
    memcpy(s_scan_results, results, sizeof(results[0]) * count);
    s_scan_count = count;
    s_scan_state = err == ESP_OK ? NET_SCAN_DONE : NET_SCAN_FAILED;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "scan %s: %d networks", err == ESP_OK ? "done" : "failed", count);

    s_scanning = false;
    if (is_configured() && net_get_status().state != NET_STATE_CONNECTED) {
        wifi_connect("after scan");
    }
    vTaskDelete(NULL);
}

esp_err_t net_scan_start(void)
{
    if (s_retry_timer == NULL) {
        return ESP_ERR_INVALID_STATE;  // Wi-Fi not started
    }
    portENTER_CRITICAL(&s_lock);
    if (s_scanning) {
        portEXIT_CRITICAL(&s_lock);
        return ESP_OK;
    }
    s_scanning = true;
    s_scan_state = NET_SCAN_RUNNING;
    portEXIT_CRITICAL(&s_lock);

    if (xTaskCreate(scan_task, "wifi_scan", 4096, NULL, 5, NULL) != pdPASS) {
        s_scanning = false;
        s_scan_state = NET_SCAN_FAILED;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

net_scan_state_t net_scan_get(net_ap_t *out, int max, int *count)
{
    portENTER_CRITICAL(&s_lock);
    const net_scan_state_t st = s_scan_state;
    int n = 0;
    if (st == NET_SCAN_DONE && out) {
        n = s_scan_count < max ? s_scan_count : max;
        memcpy(out, s_scan_results, sizeof(out[0]) * n);
    }
    portEXIT_CRITICAL(&s_lock);
    if (count) {
        *count = n;
    }
    return st;
}

// ---------------------------------------------------------------------------
// Start
// ---------------------------------------------------------------------------

bool net_get_rssi(int *rssi)
{
    wifi_ap_record_t ap;
    if (net_get_status().state != NET_STATE_CONNECTED || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return false;
    }
    *rssi = ap.rssi;
    return true;
}

esp_err_t net_start(void)
{
    setenv("TZ", CONFIG_INTERCOM_TZ, 1);
    tzset();

    char ssid[33], pass[65];
    load_credentials(ssid, sizeof(ssid), pass, sizeof(pass));
    portENTER_CRITICAL(&s_lock);
    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    portEXIT_CRITICAL(&s_lock);

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init_cfg), TAG, "wifi init");

    s_scan_done = xSemaphoreCreateBinary();
    s_retry_timer = xTimerCreate("wifi_retry", pdMS_TO_TICKS(1000), pdFALSE, NULL, retry_cb);
    s_watchdog_timer = xTimerCreate("wifi_wd", pdMS_TO_TICKS(5000), pdTRUE, NULL, watchdog_cb);
    if (s_retry_timer == NULL || s_watchdog_timer == NULL || s_scan_done == NULL) {
        return ESP_ERR_NO_MEM;
    }
    xTimerStart(s_watchdog_timer, 0);

    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "wifi evt");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL), TAG, "ip evt");

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set mode");
#if CONFIG_INTERCOM_WIFI_NO_11AX
    esp_err_t proto_err = esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
    if (proto_err != ESP_OK) {
        ESP_LOGW(TAG, "could not disable 11ax: %s", esp_err_to_name(proto_err));
    }
#endif
    // 20 MHz channels: less exposed to interference on crowded 2.4 GHz bands than HT40.
    esp_err_t bw_err = esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
    if (bw_err != ESP_OK) {
        ESP_LOGW(TAG, "could not set HT20: %s", esp_err_to_name(bw_err));
    }
    if (ssid[0]) {
        ESP_RETURN_ON_ERROR(apply_config(ssid, pass), TAG, "set config");
        set_status(NET_STATE_CONNECTING, 0);
        ESP_LOGI(TAG, "connecting to \"%s\"", ssid);
    } else {
        set_status(NET_STATE_UNCONFIGURED, 0);
        ESP_LOGW(TAG, "no Wi-Fi configured: use the settings screen");
    }
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
    // Mains powered: no modem sleep. With power saving on, the C6 missed most packets on
    // some access points (TCP connects timing out while the association stayed up).
    esp_err_t ps_err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (ps_err != ESP_OK) {
        ESP_LOGW(TAG, "could not disable Wi-Fi power save: %s", esp_err_to_name(ps_err));
    }

    esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        3, ESP_SNTP_SERVER_LIST(CONFIG_INTERCOM_NTP_SERVER, NTP_SERVER_2, NTP_SERVER_3));
    sntp_cfg.sync_cb = on_time_sync;
    ESP_RETURN_ON_ERROR(esp_netif_sntp_init(&sntp_cfg), TAG, "sntp init");
    xTaskCreate(time_task, "net_time", 6144, NULL, 2, NULL);  // ends once the time is set

    return ESP_OK;
}
