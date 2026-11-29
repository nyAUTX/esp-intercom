#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/**
 * Configure all Fermax interface pins and force every output to its safe
 * state (door opener off, buzzer mute off -> bell rings, hook off).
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

/** Connect (true) or disconnect (false) the audio interface to lines 2/6. */
void fermax_io_set_hook(bool off_hook);

/** Raw level of the call detect opto: true while the call signal is present. */
bool fermax_io_call_signal_raw(void);
