// ESP32-P4 internal temperature sensor. It measures the chip (typically 10-20 °C above the
// room), so it is a diagnostic value, not a room thermometer.

#include "driver/temperature_sensor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "ambient.h"

static const char *TAG = "chip_temp";

static temperature_sensor_handle_t s_tsens;
static SemaphoreHandle_t s_mutex;
static bool s_failed;

bool ambient_chip_temp(float *celsius)
{
    static portMUX_TYPE init_lock = portMUX_INITIALIZER_UNLOCKED;
    if (s_mutex == NULL) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        taskENTER_CRITICAL(&init_lock);
        if (s_mutex == NULL) {
            s_mutex = m;
            m = NULL;
        }
        taskEXIT_CRITICAL(&init_lock);
        if (m) {
            vSemaphoreDelete(m);
        }
        if (s_mutex == NULL) {
            return false;
        }
    }

    bool ok = false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_tsens == NULL && !s_failed) {
        // -10..80 °C: the most accurate range that covers a warm chip.
        const temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        if (temperature_sensor_install(&cfg, &s_tsens) != ESP_OK || temperature_sensor_enable(s_tsens) != ESP_OK) {
            ESP_LOGW(TAG, "temperature sensor not available");
            s_failed = true;
            s_tsens = NULL;
        }
    }
    if (s_tsens) {
        ok = temperature_sensor_get_celsius(s_tsens, celsius) == ESP_OK;
    }
    xSemaphoreGive(s_mutex);
    return ok;
}
