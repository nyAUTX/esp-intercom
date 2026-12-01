#pragma once
// Simulator state: set from the command line (sim_main.c) and the control window
// (sim_controls.c), read by the shims. Plain flags; the threads only read them.
#include <stdbool.h>
#include "net.h"

typedef struct {
    const char *fixtures;               // directory with test fixtures, NULL = live data
    volatile bool mock[SIM_MOCK_COUNT];  // firmware mock data, each switchable
    volatile bool wl_offline;           // Wiener Linien requests fail
    volatile bool oebb_offline;         // ÖBB requests fail
    volatile net_state_t wifi;          // simulated Wi-Fi state
    volatile bool ha_connected;         // Home Assistant broker reachable
    volatile float lux;                 // simulated ambient light, < 0 = no light sensor
    bool        verbose;                // log every HTTP request
} sim_options_t;

extern sim_options_t g_sim;

/** Control window next to the simulator window (LVGL on a second SDL window). */
void sim_controls_create(int main_x, int main_y, int main_w, int main_h);
/** Show or hide the control window (closing it only hides it; F2 in the main window). */
void sim_controls_toggle(void);
/** True if the SDL window ID is the control window's. */
bool sim_controls_is_window(uint32_t window_id);
/** The control window's LVGL display (NULL if it could not be opened). */
struct _lv_display_t *sim_controls_display(void);
