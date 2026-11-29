#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    NET_STATE_UNCONFIGURED,   // no SSID set
    NET_STATE_CONNECTING,
    NET_STATE_CONNECTED,
} net_state_t;

typedef struct {
    net_state_t state;
    uint32_t    ip;           // IPv4, network byte order; 0 if not connected
    uint8_t     last_reason;  // last Wi-Fi disconnect reason (0 = none since last attempt started)
    int         failed_attempts;
} net_status_t;

#define NET_SCAN_MAX 20

typedef struct {
    char   ssid[33];
    int8_t rssi;
    bool   secure;
} net_ap_t;

typedef enum {
    NET_SCAN_IDLE,
    NET_SCAN_RUNNING,
    NET_SCAN_DONE,
    NET_SCAN_FAILED,
} net_scan_state_t;

/**
 * Start Wi-Fi (via ESP32-C6), SNTP and set the timezone. Credentials come from
 * NVS (set through the settings screen), falling back to menuconfig values.
 */
esp_err_t net_start(void);

/** Snapshot of the current connection state (thread-safe). */
net_status_t net_get_status(void);

/** Signal strength of the current access point in dBm; false if not connected. */
bool net_get_rssi(int *rssi);

/** True once SNTP has set the clock at least once. */
bool net_time_synced(void);

/** Copy the configured SSID (empty string if none). */
void net_get_ssid(char *out, size_t out_size);

/** Save new credentials to NVS and (re)connect. password may be "" for open networks. */
esp_err_t net_set_credentials(const char *ssid, const char *password);

/** Start an asynchronous network scan; poll net_scan_get() for the result. */
esp_err_t net_scan_start(void);

/** Current scan state; when DONE, copies up to max results (strongest first). */
net_scan_state_t net_scan_get(net_ap_t *out, int max, int *count);

/** True if the reason code indicates a wrong password / auth failure. */
bool net_reason_is_auth_failure(uint8_t reason);
