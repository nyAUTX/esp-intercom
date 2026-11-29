#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_err.h"
#include "nvs_flash.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"

#include "fermax_io.h"
#include "net.h"
#include "transit.h"
#include "ui.h"
#include "ambient.h"
#include "ha_mqtt.h"
#include "ota.h"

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

// --------------------------------------------------------------------------
// Heap monitor (menuconfig: esp-intercom -> Log heap usage)
// --------------------------------------------------------------------------

static void heap_log(const char *where)
{
#if CONFIG_INTERCOM_HEAP_MONITOR
    ESP_LOGI("heap", "%-14s internal free %3u KB (min %3u KB, largest %3u KB) | DMA largest %3u KB | PSRAM free %5u KB",
             where,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
#endif
}

#if CONFIG_INTERCOM_HEAP_MONITOR
static void heap_monitor_task(void *arg)
{
    for (int i = 0;; i++) {
        char where[16];
        snprintf(where, sizeof(where), "t=%ds", i < 45 ? i * 2 : 90 + (i - 45) * 60);
        heap_log(where);
        vTaskDelay(pdMS_TO_TICKS(i < 45 ? 2000 : 60000));  // every 2 s for 90 s, then every minute
    }
}
#endif

// Once a minute: chip temperature and Wi-Fi signal to the log and to Home Assistant.
static void sysmon_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(10000));
    for (;;) {
        float temp;
        int rssi;
        const bool have_temp = ambient_chip_temp(&temp);
        const bool have_rssi = net_get_rssi(&rssi);
        if (have_temp) {
            ha_mqtt_report_temperature(temp);
        }
        if (have_rssi) {
            ha_mqtt_report_rssi(rssi);
        }
        ESP_LOGI(TAG, "chip %.1f °C, Wi-Fi %d dBm, MQTT %s", have_temp ? temp : 0.0f, have_rssi ? rssi : 0,
                 ha_mqtt_state() == HA_STATE_CONNECTED ? "connected" : "not connected");
        vTaskDelay(pdMS_TO_TICKS(60000));
    }
}

void app_main(void)
{
    heap_log("boot");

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
        heap_log("display");
        // Light sensor on the board's I2C bus (shared with touch/audio); optional.
        bsp_i2c_init();
        ambient_start(bsp_i2c_get_handle());
        bsp_display_backlight_on();
        ui_init();
        heap_log("ui_init");
    }

    // 4. Network: Wi-Fi via ESP32-C6, SNTP, timezone.
    ESP_ERROR_CHECK(net_start());
    heap_log("net_start");

    // 5. Departure data (waits for Wi-Fi + time on its own).
    ESP_ERROR_CHECK(transit_start());

    // 6. Home Assistant over MQTT (optional; reconnects on its own).
    ha_mqtt_start(ui_ha_callbacks(), ambient_present());
    xTaskCreate(sysmon_task, "sysmon", 3072, NULL, 1, NULL);

    // 7. Updates from GitHub releases; confirms a freshly installed image once it is online.
    ota_start();

#if CONFIG_INTERCOM_HEAP_MONITOR
    xTaskCreate(heap_monitor_task, "heapmon", 3072, NULL, 1, NULL);
#endif
    ESP_LOGI(TAG, "esp-intercom started");
}
