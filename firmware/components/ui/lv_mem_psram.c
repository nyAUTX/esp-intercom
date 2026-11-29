// LVGL memory allocator that keeps all LVGL allocations (widgets, styles, text, font glyph
// cache, draw layers) in PSRAM.
//
// Why: with the C library allocator, every small allocation (< CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL)
// lands in the scarce internal RAM. Opening the settings screen or an overview creates hundreds
// of widgets and drove internal RAM down to ~14 KB with no DMA-capable block left, which the
// Wi-Fi link (SDIO to the ESP32-C6) and TLS need. Display frame buffers are not affected: the
// LVGL adapter allocates those itself with explicit capabilities.
//
// This file is compiled into the LVGL library target (see components/ui/CMakeLists.txt) and is
// active with CONFIG_LV_USE_CUSTOM_MALLOC=y.

#include "lvgl.h"
#include "src/stdlib/lv_mem.h"

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM

#include <stdlib.h>
#include "esp_heap_caps.h"

#define LV_PSRAM_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

void lv_mem_init(void)
{
}

void lv_mem_deinit(void)
{
}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes)
{
    LV_UNUSED(mem);
    LV_UNUSED(bytes);
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool)
{
    LV_UNUSED(pool);
}

void *lv_malloc_core(size_t size)
{
    void *p = heap_caps_malloc(size, LV_PSRAM_CAPS);
    return p ? p : malloc(size);  // fall back to any RAM rather than fail
}

void *lv_realloc_core(void *p, size_t new_size)
{
    void *n = heap_caps_realloc(p, new_size, LV_PSRAM_CAPS);
    return n ? n : realloc(p, new_size);
}

void lv_free_core(void *p)
{
    heap_caps_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon_p)
{
    LV_UNUSED(mon_p);
}

lv_result_t lv_mem_test_core(void)
{
    return LV_RESULT_OK;
}

#endif /* LV_STDLIB_CUSTOM */
