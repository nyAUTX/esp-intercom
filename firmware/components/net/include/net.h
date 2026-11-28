#pragma once

#include <stdbool.h>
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
} net_status_t;

/** Start Wi-Fi station (via ESP32-C6), SNTP and set the timezone. */
esp_err_t net_start(void);

/** Snapshot of the current connection state (thread-safe). */
net_status_t net_get_status(void);

/** True once SNTP has set the clock at least once. */
bool net_time_synced(void);
