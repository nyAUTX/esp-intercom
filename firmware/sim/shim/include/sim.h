#pragma once
// Simulator options (set from the command line in sim_main.c).
#include <stdbool.h>
#include "net.h"

typedef struct {
    const char *fixtures;     // directory with test fixtures, NULL = live data
    bool        mock;         // CONFIG_TRANSIT_MOCK_DISRUPTIONS behaviour
    net_state_t wifi;         // simulated Wi-Fi state
    float       lux;          // simulated ambient light, < 0 = no light sensor
    bool        verbose;      // log every HTTP request
} sim_options_t;

extern sim_options_t g_sim;
