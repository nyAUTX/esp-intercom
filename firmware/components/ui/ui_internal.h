#pragma once
// Shared between the UI source files (not part of the public ui.h API).

#include "lvgl.h"

#define COLOR_BG        0x0f1419
#define COLOR_ROW       0x1a2028
#define COLOR_ROW_PRESS 0x26303b
#define COLOR_TEXT      0xf2f2f2
#define COLOR_MUTED     0x8a939c
#define COLOR_FLIPPED   0xf5b942
#define COLOR_REALTIME  0x3dbe6e
#define COLOR_ACCENT    0x2f7de1
#define COLOR_ERROR     0xe5534b
#define COLOR_OEBB_RED  0xe2002a

typedef struct {
    lv_font_t *clock, *date, *badge, *label, *minutes, *small, *title, *body;
} ui_fonts_t;

extern ui_fonts_t g_ui_font;

// Brightness (ui_settings.c): manual or automatic (light sensor), saved, reported to HA.
void ui_brightness_init(void);          // once, after the display started
void ui_brightness_set_manual(int pct); // also switches automatic off
void ui_brightness_set_auto(bool on);
void ui_brightness_tick(void);          // every second (LVGL task)

/** Train type icons in the detail view (settings page "Präferenzen", saved): S-Bahn (Cityjet
 *  Desiro ML / double-deck) and U-Bahn (type U / type X). */
bool ui_sbahn_icons_enabled(void);
bool ui_ubahn_icons_enabled(void);

/** Minutes until a tapped direction goes back to the default one (settings page "Präferenzen",
 *  saved), DIR_RESET_NEVER = stays until tapped again. */
int ui_dir_reset_minutes(void);

/** Open the settings screen (call from the LVGL task, e.g. an event callback). */
void ui_settings_open(void);
