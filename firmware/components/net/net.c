#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "net.h"

static const char *TAG = "net";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static net_status_t s_status = { .state = NET_STATE_UNCONFIGURED };
static volatile bool s_time_synced;
static TimerHandle_t s_retry_timer;
static int s_retry_count;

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

static void retry_cb(TimerHandle_t t)
{
    esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        // Exponential backoff: 1 s, 2 s, 4 s ... capped at 32 s.
        uint32_t delay_ms = 1000u << (s_retry_count < 5 ? s_retry_count : 5);
        s_retry_count++;
        set_status(NET_STATE_CONNECTING, 0);
        ESP_LOGW(TAG, "disconnected (reason %d), retry in %lu ms", d->reason, (unsigned long)delay_ms);
        xTimerChangePeriod(s_retry_timer, pdMS_TO_TICKS(delay_ms), 0);  // also (re)starts it
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "connected, ip " IPSTR, IP2STR(&e->ip_info.ip));
        s_retry_count = 0;
        set_status(NET_STATE_CONNECTED, e->ip_info.ip.addr);
    }
}

static void on_time_sync(struct timeval *tv)
{
    s_time_synced = true;
    ESP_LOGI(TAG, "time synchronised");
}

esp_err_t net_start(void)
{
    setenv("TZ", CONFIG_INTERCOM_TZ, 1);
    tzset();

    if (strlen(CONFIG_INTERCOM_WIFI_SSID) == 0) {
        ESP_LOGE(TAG, "no Wi-Fi SSID configured (idf.py menuconfig -> esp-intercom)");
        set_status(NET_STATE_UNCONFIGURED, 0);
        return ESP_OK;  // keep running offline; the UI shows the state
    }

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init_cfg), TAG, "wifi init");

    s_retry_timer = xTimerCreate("wifi_retry", pdMS_TO_TICKS(1000), pdFALSE, NULL, retry_cb);
    if (s_retry_timer == NULL) {
        return ESP_ERR_NO_MEM;
    }

    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "wifi evt");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL), TAG, "ip evt");

    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.sta.ssid, CONFIG_INTERCOM_WIFI_SSID, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, CONFIG_INTERCOM_WIFI_PASSWORD, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = strlen(CONFIG_INTERCOM_WIFI_PASSWORD) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wc), TAG, "set config");
    set_status(NET_STATE_CONNECTING, 0);
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");

    esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_INTERCOM_NTP_SERVER);
    sntp_cfg.sync_cb = on_time_sync;
    ESP_RETURN_ON_ERROR(esp_netif_sntp_init(&sntp_cfg), TAG, "sntp init");

    return ESP_OK;
}
