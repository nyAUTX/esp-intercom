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

/** Apply the brightness saved in the settings (call once after the display started). */
void ui_brightness_apply_saved(void);

/** Open the settings screen (call from the LVGL task, e.g. an event callback). */
void ui_settings_open(void);
