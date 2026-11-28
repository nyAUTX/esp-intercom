#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"
#include "ambient.h"

static const char *TAG = "ambient";

#define VEML_ADDR        0x10
#define VEML_REG_CONF    0x00
#define VEML_REG_PSM     0x03
#define VEML_REG_ALS     0x04
#define VEML_TIMEOUT_MS  50
#define READ_PERIOD_MS   1000

static i2c_master_dev_handle_t s_dev;
static bool s_present;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static float s_lux = -1.0f;

static esp_err_t reg_write(uint8_t reg, uint16_t value)
{
    const uint8_t buf[3] = { reg, (uint8_t)(value & 0xff), (uint8_t)(value >> 8) };  // little-endian
    return i2c_master_transmit(s_dev, buf, sizeof(buf), VEML_TIMEOUT_MS);
}

static esp_err_t reg_read(uint8_t reg, uint16_t *value)
{
    uint8_t buf[2];
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, sizeof(buf), VEML_TIMEOUT_MS);
    *value = (uint16_t)(buf[0] | (buf[1] << 8));
    return err;
}

static void set_lux(float lux)
{
    portENTER_CRITICAL(&s_lock);
    s_lux = lux;
    portEXIT_CRITICAL(&s_lock);
}

float ambient_lux(void)
{
    portENTER_CRITICAL(&s_lock);
    const float lux = s_lux;
    portEXIT_CRITICAL(&s_lock);
    return lux;
}

bool ambient_present(void)
{
    return s_present;
}

static void ambient_task(void *arg)
{
    veml_mode_t mode = VEML_MODE_HIGH;
    int errors = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(READ_PERIOD_MS));
        uint16_t raw;
        if (reg_read(VEML_REG_ALS, &raw) != ESP_OK) {
            if (++errors == 5) {
                ESP_LOGW(TAG, "sensor not responding");
                set_lux(-1.0f);
            }
            continue;
        }
        errors = 0;
        set_lux(veml7700_lux(raw, mode));

        const veml_mode_t next = veml7700_next_mode(mode, raw);
        if (next != mode && reg_write(VEML_REG_CONF, veml7700_conf(next)) == ESP_OK) {
            mode = next;  // the next reading (1 s later) uses the new range
        }
    }
}

esp_err_t ambient_start(i2c_master_bus_handle_t bus)
{
    if (bus == NULL || i2c_master_probe(bus, VEML_ADDR, VEML_TIMEOUT_MS) != ESP_OK) {
        ESP_LOGI(TAG, "no VEML7700 at 0x%02x - automatic brightness unavailable", VEML_ADDR);
        return ESP_ERR_NOT_FOUND;
    }
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = VEML_ADDR,
        .scl_speed_hz = 100000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &cfg, &s_dev), TAG, "add device");
    ESP_RETURN_ON_ERROR(reg_write(VEML_REG_PSM, 0), TAG, "psm");
    ESP_RETURN_ON_ERROR(reg_write(VEML_REG_CONF, veml7700_conf(VEML_MODE_HIGH)), TAG, "conf");
    s_present = true;
    if (xTaskCreate(ambient_task, "ambient", 3072, NULL, 3, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "VEML7700 found");
    return ESP_OK;
}
