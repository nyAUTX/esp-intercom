// Logging, timer, error names and the libc gaps (strlcpy, Vienna localtime_r).
#include <stdarg.h>
#include <stdio.h>
#include <windows.h>
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "vienna_time.h"

int64_t esp_timer_get_time(void)
{
    static LARGE_INTEGER freq, start;
    LARGE_INTEGER now;
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
    }
    QueryPerformanceCounter(&now);
    return (int64_t)((now.QuadPart - start.QuadPart) * 1000000 / freq.QuadPart);
}

void sim_log(char level, const char *tag, const char *fmt, ...)
{
    static CRITICAL_SECTION lock;
    static LONG init;
    if (InterlockedCompareExchange(&init, 1, 0) == 0) {
        InitializeCriticalSection(&lock);
        init = 2;
    }
    while (init != 2) {
        Sleep(0);
    }
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    EnterCriticalSection(&lock);
    printf("%c (%lld) %s: %s\n", level, (long long)(esp_timer_get_time() / 1000), tag, msg);
    fflush(stdout);
    LeaveCriticalSection(&lock);
}

const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case ESP_OK: return "ESP_OK";
    case ESP_FAIL: return "ESP_FAIL";
    case ESP_ERR_NO_MEM: return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG: return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE: return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE: return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND: return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED: return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_TIMEOUT: return "ESP_ERR_TIMEOUT";
    case ESP_ERR_NVS_NOT_FOUND: return "ESP_ERR_NVS_NOT_FOUND";
    case ESP_ERR_NVS_INVALID_LENGTH: return "ESP_ERR_NVS_INVALID_LENGTH";
    default: return "UNKNOWN ERROR";
    }
}

size_t strlcpy(char *dst, const char *src, size_t size)
{
    const size_t len = strlen(src);
    if (size > 0) {
        const size_t n = len < size - 1 ? len : size - 1;
        memcpy(dst, src, n);
        dst[n] = '\0';
    }
    return len;
}

struct tm *sim_localtime_r(const time_t *t, struct tm *out)
{
    const int64_t utc = (int64_t)*t;
    const bool summer = vt_is_eu_summer_time(utc);
    const __time64_t local = (__time64_t)(utc + (summer ? 7200 : 3600));
    if (_gmtime64_s(out, &local) != 0) {
        return NULL;
    }
    out->tm_isdst = summer;
    return out;
}
