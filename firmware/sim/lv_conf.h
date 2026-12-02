// LVGL configuration of the PC simulator. Mirrors the firmware's sdkconfig (CONFIG_LV_*) where
// it affects the look; everything not set here uses LVGL's defaults (lv_conf_internal.h).
#pragma once
#define LV_CONF_H

#define LV_COLOR_DEPTH 16  // as on the board (RGB565)

#define LV_USE_STDLIB_MALLOC  LV_STDLIB_CLIB  // board: CUSTOM (PSRAM allocator), same behaviour
#define LV_USE_STDLIB_STRING  LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB

#define LV_DEF_REFR_PERIOD 15
#define LV_DPI_DEF         130
#define LV_USE_OS          LV_OS_NONE  // board: FreeRTOS with 2 draw units

#define LV_USE_DRAW_SW       1
#define LV_DRAW_SW_COMPLEX   1
#define LV_CACHE_DEF_SIZE    0
#define LV_IMAGE_HEADER_CACHE_DEF_CNT 0
#define LV_GRADIENT_MAX_STOPS 2
#define LV_OBJ_STYLE_CACHE   1

#define LV_USE_ASSERT_NULL   1
#define LV_USE_ASSERT_MALLOC 1
#define LV_USE_LOG           1
#define LV_LOG_LEVEL         LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF        1

#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_24 1
#define LV_FONT_MONTSERRAT_32 1
#define LV_FONT_MONTSERRAT_48 1
#define LV_FONT_DEFAULT       &lv_font_montserrat_14
#define LV_USE_FONT_COMPRESSED  1
#define LV_USE_FONT_PLACEHOLDER 1
#define LV_TXT_ENC            LV_TXT_ENC_UTF8
#define LV_TXT_BREAK_CHARS    " ,.;:-_)}"

#define LV_USE_TINY_TTF               1
#define LV_TINY_TTF_CACHE_GLYPH_CNT   256
#define LV_TINY_TTF_CACHE_KERNING_CNT 256

#define LV_USE_THEME_DEFAULT            1
#define LV_THEME_DEFAULT_DARK           0
#define LV_THEME_DEFAULT_GROW           1
#define LV_THEME_DEFAULT_TRANSITION_TIME 80
#define LV_USE_OBSERVER 1

#define LV_USE_SDL              1
#define LV_SDL_INCLUDE_PATH     <SDL2/SDL.h>
#define LV_SDL_RENDER_MODE      LV_DISPLAY_RENDER_MODE_DIRECT
#define LV_SDL_BUF_COUNT        1
#define LV_SDL_ACCELERATED      1
#define LV_SDL_FULLSCREEN       0
#define LV_SDL_DIRECT_EXIT      1
#define LV_SDL_MOUSEWHEEL_MODE  LV_SDL_MOUSEWHEEL_MODE_ENCODER

#define LV_BUILD_EXAMPLES 0
#define LV_BUILD_DEMOS    0
