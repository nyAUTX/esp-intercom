#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/**
 * Configure the two Fermax interface outputs and force them to their safe
 * state (OC1 door opener off, OC2 buzzer mute off -> bell rings). The original
 * handset stays connected and handles calls and talking.
 * Must be the first thing app_main() does.
 */
esp_err_t fermax_io_init(void);

/**
 * Pulse the door opener (short terminal 1 to 3). The pulse length is clamped
 * to CONFIG_FERMAX_DOOR_PULSE_MAX_MS; 0 selects the default length.
 * Calling again while a pulse is running restarts the pulse.
 */
esp_err_t fermax_io_door_pulse(uint32_t ms);

/** Mute (true) or unmute (false) the original Fermax buzzer. */
void fermax_io_set_buzzer_mute(bool mute);
