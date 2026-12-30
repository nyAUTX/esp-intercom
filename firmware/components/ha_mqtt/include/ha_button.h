#pragma once
// Optional on/off state of the three Home Assistant buttons. Plain C, tested on the host.

#include <stdint.h>

typedef enum {
    HA_BUTTON_STATE_NONE,  // never set or cleared: the button only fires its trigger
    HA_BUTTON_STATE_OFF,
    HA_BUTTON_STATE_ON,
} ha_button_state_t;

/** MQTT payload -> state: "ON"/"1"/"true", "OFF"/"0"/"false" (any case). Anything else, e.g.
 *  "", "None" or "unavailable", clears the state. */
ha_button_state_t ha_button_state_parse(const char *payload);

/** State -> MQTT payload: "ON", "OFF" or "None" (Home Assistant shows "unknown"). */
const char *ha_button_state_payload(ha_button_state_t state);

/** Icon code point to show: icon_off while the state is off and there is one (not 0), else icon. */
uint32_t ha_button_icon(ha_button_state_t state, uint32_t icon, uint32_t icon_off);
