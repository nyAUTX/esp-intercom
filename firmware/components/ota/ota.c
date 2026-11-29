// Self-update from GitHub releases - see ota.h.

#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "cJSON.h"
#include "net.h"
#include "ota.h"

static const char *TAG = "ota";

#define API_URL          "https://api.github.com/repos/" CONFIG_INTERCOM_OTA_REPO "/releases/latest"
#define ASSET_NAME       "esp_intercom.bin"
#define USER_AGENT       "esp-intercom-ota"
#define API_MAX_BYTES    (64 * 1024)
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

// ---- GitHub API ----

typedef struct {
    char *buf;
    int len;
} body_t;

static esp_err_t on_api_event(esp_http_client_event_t *e)
{
    body_t *b = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b->len + e->data_len < API_MAX_BYTES) {
        memcpy(b->buf + b->len, e->data, e->data_len);
        b->len += e->data_len;
    }
    return ESP_OK;
}

// Latest release: tag and download URL of the firmware asset. ESP_OK only if both found.
// Any HTTP response at all confirms a pending image (Wi-Fi, DNS and TLS work).
static esp_err_t fetch_latest(char *tag, size_t tag_size, char **url)
{
    body_t b = { .buf = heap_caps_malloc(API_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) };
    if (b.buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_config_t cfg = {
        .url = API_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
        .user_agent = USER_AGENT,
        .event_handler = on_api_event,
        .user_data = &b,
        .buffer_size = 4096,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_http_client_set_header(client, "Accept", "application/vnd.github+json");
    esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "GitHub API: %s", esp_err_to_name(err));
        free(b.buf);
        return err;
    }
    confirm_image();
    if (status != 200) {
        ESP_LOGW(TAG, "GitHub API: HTTP %d", status);  // 404 = no release yet, 403 = rate limit
        free(b.buf);
        return ESP_FAIL;
    }

    err = ESP_FAIL;
    cJSON *root = cJSON_ParseWithLength(b.buf, b.len);
    free(b.buf);
    const cJSON *t = cJSON_GetObjectItem(root, "tag_name");
    const cJSON *assets = cJSON_GetObjectItem(root, "assets");
    if (cJSON_IsString(t)) {
        strlcpy(tag, t->valuestring, tag_size);
        const cJSON *a;
        cJSON_ArrayForEach(a, assets) {
            const cJSON *name = cJSON_GetObjectItem(a, "name");
            const cJSON *u = cJSON_GetObjectItem(a, "browser_download_url");
            if (cJSON_IsString(name) && strcmp(name->valuestring, ASSET_NAME) == 0 && cJSON_IsString(u)) {
                *url = strdup(u->valuestring);
                err = *url ? ESP_OK : ESP_ERR_NO_MEM;
                break;
            }
        }
        if (err == ESP_FAIL) {
            ESP_LOGW(TAG, "release %s has no %s", tag, ASSET_NAME);
        }
    } else {
        ESP_LOGW(TAG, "GitHub API: no tag_name in the response");
    }
    cJSON_Delete(root);
    return err;
}

// ---- Download + flash ----

static esp_err_t install(const char *url, const char *tag)
{
    ESP_LOGI(TAG, "installing %s from %s", tag, url);
    set_state(OTA_STATE_DOWNLOADING, tag, 0);
    esp_http_client_config_t http = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 30000,
        .user_agent = USER_AGENT,
        .buffer_size = 4096,     // the redirect to GitHub's asset storage has long headers
        .buffer_size_tx = 2048,  // and a long signed URL
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t cfg = { .http_config = &http };
    esp_https_ota_handle_t h = NULL;
    esp_err_t err = esp_https_ota_begin(&cfg, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "download failed to start: %s", esp_err_to_name(err));
        return err;
    }

    // Refuse anything that is not this project or not the release it claims to be.
    esp_app_desc_t desc;
    err = esp_https_ota_get_img_desc(h, &desc);
    if (err == ESP_OK && strcmp(desc.project_name, esp_app_get_description()->project_name) != 0) {
        ESP_LOGE(TAG, "image is project \"%s\", not \"%s\"", desc.project_name,
                 esp_app_get_description()->project_name);
        err = ESP_ERR_INVALID_VERSION;
    } else if (err == ESP_OK && strcmp(desc.version, tag) != 0) {
        ESP_LOGE(TAG, "image is version \"%s\", release is \"%s\"", desc.version, tag);
        err = ESP_ERR_INVALID_VERSION;
    }

    const int total = esp_https_ota_get_image_size(h);
    int last_pct = -1;
    while (err == ESP_OK) {
        err = esp_https_ota_perform(h);
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
            break;
        }
        err = ESP_OK;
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
        return err;
    }
    err = esp_https_ota_finish(h);  // verifies the image, sets the boot partition
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "image rejected: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGW(TAG, "update to %s installed, restarting", tag);
    vTaskDelay(pdMS_TO_TICKS(500));  // let the log out
    esp_restart();
    return ESP_OK;  // not reached
}

// One check; returns seconds until the next one.
static int check(void)
{
    const bool force = s_force;
    s_force = false;
    set_state(OTA_STATE_CHECKING, NULL, 0);

    char tag[32] = "";
    char *url = NULL;
    if (fetch_latest(tag, sizeof(tag), &url) != ESP_OK) {
        set_state(OTA_STATE_FAILED, NULL, 0);
        return RETRY_S;
    }
    const char *running = ota_running_version();
    int next = CONFIG_INTERCOM_OTA_INTERVAL_MIN * 60;
    if ((force || s_auto) && ota_should_update(running, tag, force)) {
        if (install(url, tag) != ESP_OK) {
            set_state(OTA_STATE_FAILED, tag, 0);
            next = RETRY_S;
        }
    } else if (ota_should_update(running, tag, true)) {
        ESP_LOGI(TAG, "release %s available (running %s, %s: install by hand)", tag, running,
                 s_auto ? "development build" : "automatic updates off");
        set_state(OTA_STATE_AVAILABLE, tag, 0);
    } else {
        ESP_LOGI(TAG, "up to date (%s, latest release %s)", running, tag);
        set_state(OTA_STATE_UP_TO_DATE, tag, 0);
    }
    free(url);
    return next;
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
