#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_check.h"
#include "nvs.h"
#include "fermax_io.h"
#include "fermax_relay.h"

// Wiring: hardware/interface (KiCad), OC1 = U2, OC2 = U3.

static const char *TAG = "fermax_io";

#define PIN_DOOR        ((gpio_num_t)CONFIG_FERMAX_GPIO_DOOR)
#define PIN_BUZZER_MUTE ((gpio_num_t)CONFIG_FERMAX_GPIO_BUZZER_MUTE)

static esp_timer_handle_t s_door_timer;
static bool s_mute;           // wanted bell state, independent of the relay type
static bool s_normally_open;  // OC2 relay type (NVS "fermax"/"relay_no")

static void buzzer_apply(void)
{
    gpio_set_level(PIN_BUZZER_MUTE, fermax_mute_level(s_normally_open, s_mute));
}

static void door_off_cb(void *arg)
{
    gpio_set_level(PIN_DOOR, 0);
    ESP_LOGI(TAG, "door opener released");
}

esp_err_t fermax_io_init(void)
{
    // Latch the inactive level before enabling the output drivers. The relay type is not known
    // yet (NVS comes later): both outputs start de-energised.
    gpio_set_level(PIN_DOOR, 0);
    gpio_set_level(PIN_BUZZER_MUTE, 0);

    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << PIN_DOOR) | (1ULL << PIN_BUZZER_MUTE),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,  // in addition to the 10k on the relay module
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&out_cfg), TAG, "outputs");

    const esp_timer_create_args_t targs = { .callback = door_off_cb, .name = "door_off" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&targs, &s_door_timer), TAG, "timer");

    ESP_LOGI(TAG, "safe state set (door=GPIO%d mute=GPIO%d)", PIN_DOOR, PIN_BUZZER_MUTE);
    return ESP_OK;
}

esp_err_t fermax_io_door_pulse(uint32_t ms)
{
    if (ms == 0) {
        ms = CONFIG_FERMAX_DOOR_PULSE_DEFAULT_MS;
    }
    if (ms > CONFIG_FERMAX_DOOR_PULSE_MAX_MS) {
        ms = CONFIG_FERMAX_DOOR_PULSE_MAX_MS;
    }
    esp_timer_stop(s_door_timer);  // returns an error if not running; harmless
    gpio_set_level(PIN_DOOR, 1);
    ESP_LOGI(TAG, "door opener pulse %lu ms", (unsigned long)ms);
    return esp_timer_start_once(s_door_timer, (uint64_t)ms * 1000);
}

void fermax_io_load_relay_type(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open("fermax", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "relay_no", &v);
        nvs_close(h);
    }
    s_normally_open = v != 0;
    buzzer_apply();
    ESP_LOGI(TAG, "buzzer relay: normally %s", s_normally_open ? "open" : "closed");
}

void fermax_io_set_buzzer_mute(bool mute)
{
    s_mute = mute;
    buzzer_apply();
}

bool fermax_io_buzzer_normally_open(void)
{
    return s_normally_open;
}

void fermax_io_set_buzzer_normally_open(bool normally_open)
{
    s_normally_open = normally_open;
    buzzer_apply();
    nvs_handle_t h;
    if (nvs_open("fermax", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "relay_no", normally_open ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "buzzer relay set to normally %s", normally_open ? "open" : "closed");
}
