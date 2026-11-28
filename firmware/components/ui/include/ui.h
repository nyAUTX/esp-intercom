#pragma once

#include "ha_mqtt.h"

/** Build the home screen. Call once after the display has started. */
void ui_init(void);

/** Callbacks for Home Assistant commands (applied in the LVGL task). */
const ha_callbacks_t *ui_ha_callbacks(void);
