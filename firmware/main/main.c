#include "esp_log.h"
#include "esp_err.h"
#include "nvs_flash.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"

#include "fermax_io.h"
#include "net.h"
#include "transit.h"
#include "ui.h"

static const char *TAG = "main";

static void nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

void app_main(void)
{
    // 1. Intercom outputs to their safe state before anything else runs.
    ESP_ERROR_CHECK(fermax_io_init());

    // 2. Persistent storage (Wi-Fi driver needs it).
    nvs_init();

    // 3. Display + touch + LVGL (Waveshare BSP).
    bsp_display_cfg_t cfg = {
        .lv_adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG(),
        .rotation = ESP_LV_ADAPTER_ROTATE_0,
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL,
        .touch_flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },
    };
    if (bsp_display_start_with_config(&cfg) == NULL) {
        ESP_LOGE(TAG, "display init failed");
    } else {
        bsp_display_backlight_on();
        ui_init();
    }

    // 4. Network: Wi-Fi via ESP32-C6, SNTP, timezone.
    ESP_ERROR_CHECK(net_start());

    // 5. Departure data (waits for Wi-Fi + time on its own).
    ESP_ERROR_CHECK(transit_start());

    ESP_LOGI(TAG, "esp-intercom started");
}
