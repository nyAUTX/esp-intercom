// Self-update from GitHub releases - see ota.h.

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "net.h"
#include "ota.h"

static const char *TAG = "ota";

// Documented stable link to an asset of the latest release (no API, no rate limit).
// The file name is fixed in .github/workflows/firmware.yml.
#define LATEST_URL       "https://github.com/" CONFIG_INTERCOM_OTA_REPO "/releases/latest/download/esp_intercom.bin"
#define USER_AGENT       "esp-intercom-ota"
#define FIRST_CHECK_S    60                  // after the network is up
#define RETRY_S          (10 * 60)           // after a failed check
#define CONFIRM_DEADLINE_S (15 * 60)         // new image must reach GitHub within this time

static SemaphoreHandle_t s_lock;
static ota_status_t s_status;
static TaskHandle_t s_task;
static volatile bool s_force;                // next check installs even on a development build
static volatile bool s_auto = true;          // install newer releases automatically (NVS "ota"/"auto")
static bool s_pending_verify;                // running a fresh update that is not confirmed yet

static void set_state(ota_state_t state, const char *latest, int progress)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.state = state;
    if (latest) {
        strlcpy(s_status.latest, latest, sizeof(s_status.latest));
    }
    s_status.progress = progress;
    xSemaphoreGive(s_lock);
}

ota_status_t ota_get_status(void)
{
    ota_status_t st = { 0 };
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        st = s_status;
        xSemaphoreGive(s_lock);
    }
    return st;
}

const char *ota_running_version(void)
{
    return esp_app_get_description()->version;
}

bool ota_auto_enabled(void)
{
    return s_auto;
}

void ota_set_auto(bool on)
{
    s_auto = on;
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "auto", on ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "automatic updates %s", on ? "on" : "off");
    if (on) {
        ota_check_now(false);  // pick up a release that is already waiting
    }
}

void ota_check_now(bool install)
{
    if (install) {
        s_force = true;
    }
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

// The network works far enough to update again: keep this image.
static void confirm_image(void)
{
    if (s_pending_verify) {
        s_pending_verify = false;
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "firmware %s confirmed", ota_running_version());
    }
}

// ---- Check + install in one download ----
//
// Same pattern as ESP-IDF's advanced_https_ota example: open the image, read only its header
// (esp_app_desc_t: project name and version), and either continue the download or abort.
// Nothing is written to flash before the first esp_https_ota_perform(), so a check that finds
// nothing new costs one HTTPS request and a few KB.

// One check; returns seconds until the next one.
static int check(void)
{
    const bool force = s_force;
    s_force = false;
    set_state(OTA_STATE_CHECKING, NULL, 0);

    esp_http_client_config_t http = {
        .url = LATEST_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 30000,
        .user_agent = USER_AGENT,
        .buffer_size = 4096,     // GitHub redirects to its asset storage: long headers
        .buffer_size_tx = 2048,  // and a long signed URL
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t cfg = { .http_config = &http };
    esp_https_ota_handle_t h = NULL;
    esp_err_t err = esp_https_ota_begin(&cfg, &h);
    if (err != ESP_OK) {
        // 404: no release with that file yet; otherwise network/TLS trouble.
        ESP_LOGW(TAG, "update check failed: %s", esp_err_to_name(err));
        set_state(OTA_STATE_FAILED, NULL, 0);
        return RETRY_S;
    }
    confirm_image();  // Wi-Fi, DNS and TLS to GitHub work: a fresh update can stay

    esp_app_desc_t desc;
    err = esp_https_ota_get_img_desc(h, &desc);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "could not read the image header: %s", esp_err_to_name(err));
        esp_https_ota_abort(h);
        set_state(OTA_STATE_FAILED, NULL, 0);
        return RETRY_S;
    }
    // Refuse anything that is not this project or not a proper release version.
    const char *running = ota_running_version();
    int v[3];
    if (strcmp(desc.project_name, esp_app_get_description()->project_name) != 0 ||
        !ota_parse_release(desc.version, v)) {
        ESP_LOGE(TAG, "latest release is not an %s release image (project \"%s\", version \"%s\")",
                 esp_app_get_description()->project_name, desc.project_name, desc.version);
        esp_https_ota_abort(h);
        set_state(OTA_STATE_FAILED, NULL, 0);
        return RETRY_S;
    }
    const char *tag = desc.version;  // release builds carry their tag as version (FW_VERSION in CI)

    if (!((force || s_auto) && ota_should_update(running, tag, force))) {
        esp_https_ota_abort(h);  // nothing written yet
        if (ota_should_update(running, tag, true)) {
            ESP_LOGI(TAG, "release %s available (running %s, %s: install by hand)", tag, running,
                     s_auto ? "development build" : "automatic updates off");
            set_state(OTA_STATE_AVAILABLE, tag, 0);
        } else {
            ESP_LOGI(TAG, "up to date (%s, latest release %s)", running, tag);
            set_state(OTA_STATE_UP_TO_DATE, tag, 0);
        }
        return CONFIG_INTERCOM_OTA_INTERVAL_MIN * 60;
    }

    // Newer: keep downloading into the other slot.
    ESP_LOGI(TAG, "installing %s (running %s)", tag, running);
    set_state(OTA_STATE_DOWNLOADING, tag, 0);
    const int total = esp_https_ota_get_image_size(h);
    int last_pct = -1;
    for (;;) {
        err = esp_https_ota_perform(h);
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
            break;
        }
        if (total > 0) {
            const int pct = (int)((int64_t)esp_https_ota_get_image_len_read(h) * 100 / total);
            if (pct != last_pct) {
                set_state(OTA_STATE_DOWNLOADING, NULL, pct);
                if (pct % 10 == 0) {
                    ESP_LOGI(TAG, "%d %%", pct);
                }
                last_pct = pct;
            }
        }
    }
    if (err == ESP_OK && !esp_https_ota_is_complete_data_received(h)) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK) {
        esp_https_ota_abort(h);
        ESP_LOGE(TAG, "update failed: %s", esp_err_to_name(err));
        set_state(OTA_STATE_FAILED, tag, 0);
        return RETRY_S;
    }
    err = esp_https_ota_finish(h);  // verifies the image, sets the boot partition
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "image rejected: %s", esp_err_to_name(err));
        set_state(OTA_STATE_FAILED, tag, 0);
        return RETRY_S;
    }
    ESP_LOGW(TAG, "update to %s installed, restarting", tag);
    vTaskDelay(pdMS_TO_TICKS(500));  // let the log out
    esp_restart();
    return 0;  // not reached
}

static void ota_task(void *arg)
{
    const int64_t start_s = esp_timer_get_time() / 1000000;
    int wait_s = s_pending_verify ? 5 : FIRST_CHECK_S;  // a fresh update proves itself right away
    for (;;) {
        // Wait for the network (and the clock: TLS checks certificate dates).
        while (net_get_status().state != NET_STATE_CONNECTED || !net_time_synced()) {
            if (s_pending_verify && esp_timer_get_time() / 1000000 - start_s > CONFIRM_DEADLINE_S) {
                ESP_LOGE(TAG, "new firmware never got online: rolling back");
                esp_ota_mark_app_invalid_rollback_and_reboot();
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_s * 1000));  // a manual check skips the wait
        if (net_get_status().state != NET_STATE_CONNECTED) {
            continue;
        }
        wait_s = check();
        if (s_pending_verify && esp_timer_get_time() / 1000000 - start_s > CONFIRM_DEADLINE_S) {
            ESP_LOGE(TAG, "new firmware cannot reach GitHub: rolling back");
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
        if (s_pending_verify) {
            wait_s = 30;  // not confirmed yet: try again soon
        }
    }
}

void ota_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    nvs_handle_t h;
    uint8_t v = 1;
    if (nvs_open("ota", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "auto", &v);
        nvs_close(h);
    }
    s_auto = v != 0;
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        s_pending_verify = true;
        ESP_LOGW(TAG, "first start of %s: confirmed once GitHub is reachable", ota_running_version());
    }
    ESP_LOGI(TAG, "firmware %s on %s, updates from github.com/%s%s", ota_running_version(), running->label,
             CONFIG_INTERCOM_OTA_REPO, CONFIG_INTERCOM_OTA_ENABLE ? "" : " (disabled)");
#if CONFIG_INTERCOM_OTA_ENABLE
    xTaskCreate(ota_task, "ota", 8192, NULL, 2, &s_task);
#else
    confirm_image();
#endif
}
