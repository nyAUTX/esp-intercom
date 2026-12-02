// NVS in memory, saved to a text file on nvs_commit. One line per entry:
//   <namespace> TAB <key> TAB u8|str|blob TAB <value>   (value with \t \n \\ escaped)
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "esp_log.h"
#include "nvs.h"

#define MAX_ENTRIES 128
#define MAX_NS      16

typedef struct {
    char ns[16];
    char key[16];
    bool is_str;
    bool is_blob;  // value holds hex digits
    char value[256];
} entry_t;

static entry_t s_entries[MAX_ENTRIES];
static int s_count;
static char s_ns[MAX_NS][16];  // handle = index + 1
static int s_ns_count;
static char s_path[MAX_PATH];
static CRITICAL_SECTION s_lock;

static void unescape(char *s)
{
    char *w = s;
    for (const char *r = s; *r; r++) {
        if (*r == '\\' && r[1]) {
            r++;
            *w++ = *r == 't' ? '\t' : *r == 'n' ? '\n' : *r;
        } else {
            *w++ = *r;
        }
    }
    *w = '\0';
}

void sim_nvs_init(const char *path)
{
    InitializeCriticalSection(&s_lock);
    strlcpy(s_path, path, sizeof(s_path));
    FILE *f = fopen(s_path, "rb");
    if (f == NULL) {
        ESP_LOGI("nvs", "new store %s", s_path);
        return;
    }
    char line[512];
    while (s_count < MAX_ENTRIES && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *ns = strtok(line, "\t"), *key = strtok(NULL, "\t"), *type = strtok(NULL, "\t");
        char *value = strtok(NULL, "");
        if (ns == NULL || key == NULL || type == NULL) {
            continue;
        }
        entry_t *e = &s_entries[s_count++];
        strlcpy(e->ns, ns, sizeof(e->ns));
        strlcpy(e->key, key, sizeof(e->key));
        e->is_str = strcmp(type, "str") == 0;
        e->is_blob = strcmp(type, "blob") == 0;
        strlcpy(e->value, value ? value : "", sizeof(e->value));
        unescape(e->value);
    }
    fclose(f);
    ESP_LOGI("nvs", "loaded %d entries from %s", s_count, s_path);
}

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out_handle)
{
    (void)mode;
    EnterCriticalSection(&s_lock);
    int i = 0;
    while (i < s_ns_count && strcmp(s_ns[i], name) != 0) {
        i++;
    }
    if (i == s_ns_count && s_ns_count < MAX_NS) {
        strlcpy(s_ns[s_ns_count++], name, sizeof(s_ns[0]));
    }
    LeaveCriticalSection(&s_lock);
    if (i >= MAX_NS) {
        return ESP_ERR_NO_MEM;
    }
    *out_handle = (nvs_handle_t)(i + 1);
    return ESP_OK;
}

static entry_t *find(nvs_handle_t h, const char *key, bool create)
{
    if (h == 0 || h > (nvs_handle_t)s_ns_count) {
        return NULL;
    }
    const char *ns = s_ns[h - 1];
    for (int i = 0; i < s_count; i++) {
        if (strcmp(s_entries[i].ns, ns) == 0 && strcmp(s_entries[i].key, key) == 0) {
            return &s_entries[i];
        }
    }
    if (!create || s_count >= MAX_ENTRIES) {
        return NULL;
    }
    entry_t *e = &s_entries[s_count++];
    memset(e, 0, sizeof(*e));
    strlcpy(e->ns, ns, sizeof(e->ns));
    strlcpy(e->key, key, sizeof(e->key));
    return e;
}

esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out_value)
{
    EnterCriticalSection(&s_lock);
    const entry_t *e = find(h, key, false);
    if (e && !e->is_str) {
        *out_value = (uint8_t)atoi(e->value);
    }
    LeaveCriticalSection(&s_lock);
    return e && !e->is_str ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t value)
{
    EnterCriticalSection(&s_lock);
    entry_t *e = find(h, key, true);
    if (e) {
        e->is_str = false;
        e->is_blob = false;
        snprintf(e->value, sizeof(e->value), "%u", value);
    }
    LeaveCriticalSection(&s_lock);
    return e ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out_value, size_t *length)
{
    esp_err_t err = ESP_OK;
    EnterCriticalSection(&s_lock);
    const entry_t *e = find(h, key, false);
    if (e == NULL || !e->is_str) {
        err = ESP_ERR_NVS_NOT_FOUND;
    } else {
        const size_t need = strlen(e->value) + 1;
        if (out_value == NULL) {
            *length = need;
        } else if (*length < need) {
            err = ESP_ERR_NVS_INVALID_LENGTH;
        } else {
            memcpy(out_value, e->value, need);
            *length = need;
        }
    }
    LeaveCriticalSection(&s_lock);
    return err;
}

esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *value)
{
    EnterCriticalSection(&s_lock);
    entry_t *e = find(h, key, true);
    if (e) {
        e->is_str = true;
        e->is_blob = false;
        strlcpy(e->value, value, sizeof(e->value));
    }
    LeaveCriticalSection(&s_lock);
    return e ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out_value, size_t *length)
{
    esp_err_t err = ESP_OK;
    EnterCriticalSection(&s_lock);
    const entry_t *e = find(h, key, false);
    if (e == NULL || !e->is_blob) {
        err = ESP_ERR_NVS_NOT_FOUND;
    } else {
        const size_t need = strlen(e->value) / 2;
        if (out_value == NULL) {
            *length = need;
        } else if (*length < need) {
            err = ESP_ERR_NVS_INVALID_LENGTH;
        } else {
            for (size_t i = 0; i < need; i++) {
                unsigned v = 0;
                sscanf(e->value + 2 * i, "%2x", &v);
                ((uint8_t *)out_value)[i] = (uint8_t)v;
            }
            *length = need;
        }
    }
    LeaveCriticalSection(&s_lock);
    return err;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t length)
{
    if (length * 2 + 1 > sizeof(s_entries[0].value)) {
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    EnterCriticalSection(&s_lock);
    entry_t *e = find(h, key, true);
    if (e) {
        e->is_str = false;
        e->is_blob = true;
        for (size_t i = 0; i < length; i++) {
            sprintf(e->value + 2 * i, "%02x", ((const uint8_t *)value)[i]);
        }
        e->value[2 * length] = '\0';
    }
    LeaveCriticalSection(&s_lock);
    return e ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    EnterCriticalSection(&s_lock);
    FILE *f = fopen(s_path, "wb");
    if (f) {
        for (int i = 0; i < s_count; i++) {
            const entry_t *e = &s_entries[i];
            fprintf(f, "%s\t%s\t%s\t", e->ns, e->key, e->is_blob ? "blob" : e->is_str ? "str" : "u8");
            for (const char *p = e->value; *p; p++) {
                if (*p == '\t' || *p == '\n' || *p == '\\') {
                    fputc('\\', f);
                    fputc(*p == '\t' ? 't' : *p == '\n' ? 'n' : '\\', f);
                } else {
                    fputc(*p, f);
                }
            }
            fputc('\n', f);
        }
        fclose(f);
    }
    LeaveCriticalSection(&s_lock);
    return f ? ESP_OK : ESP_FAIL;
}

void nvs_close(nvs_handle_t h)
{
    (void)h;
}
