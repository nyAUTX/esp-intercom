#include <strings.h>
#include "ha_button.h"

ha_button_state_t ha_button_state_parse(const char *payload)
{
    if (strcasecmp(payload, "ON") == 0 || strcasecmp(payload, "1") == 0 || strcasecmp(payload, "true") == 0) {
        return HA_BUTTON_STATE_ON;
    }
    if (strcasecmp(payload, "OFF") == 0 || strcasecmp(payload, "0") == 0 || strcasecmp(payload, "false") == 0) {
        return HA_BUTTON_STATE_OFF;
    }
    return HA_BUTTON_STATE_NONE;
}

const char *ha_button_state_payload(ha_button_state_t state)
{
    return state == HA_BUTTON_STATE_ON ? "ON" : state == HA_BUTTON_STATE_OFF ? "OFF" : "None";
}

uint32_t ha_button_icon(ha_button_state_t state, uint32_t icon, uint32_t icon_off)
{
    return state == HA_BUTTON_STATE_OFF && icon_off != 0 ? icon_off : icon;
}
