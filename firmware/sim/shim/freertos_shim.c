// FreeRTOS mutexes, tasks and queues on Win32.
#include <process.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "freertos/FreeRTOS.h"

static DWORD wait_ms(TickType_t ticks)
{
    return ticks == portMAX_DELAY ? INFINITE : (DWORD)ticks;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return CreateMutexW(NULL, FALSE, NULL);
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t wait)
{
    return WaitForSingleObject((HANDLE)sem, wait_ms(wait)) == WAIT_OBJECT_0 ? pdTRUE : pdFALSE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t sem)
{
    return ReleaseMutex((HANDLE)sem) ? pdTRUE : pdFALSE;
}

typedef struct {
    TaskFunction_t fn;
    void          *arg;
} task_start_t;

static unsigned __stdcall task_entry(void *p)
{
    task_start_t s = *(task_start_t *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio,
                       TaskHandle_t *out)
{
    (void)name, (void)prio;
    task_start_t *s = malloc(sizeof(*s));
    if (s == NULL) {
        return pdFAIL;
    }
    s->fn = fn;
    s->arg = arg;
    // The PC needs more stack than the ESP32 for the same code (64-bit, no -Os).
    const uintptr_t h = _beginthreadex(NULL, stack < 256 * 1024 ? 256 * 1024 : stack, task_entry, s, 0, NULL);
    if (h == 0) {
        free(s);
        return pdFAIL;
    }
    if (out) {
        *out = (TaskHandle_t)h;
    } else {
        CloseHandle((HANDLE)h);
    }
    return pdPASS;
}

void vTaskDelay(TickType_t ticks)
{
    Sleep((DWORD)ticks);
}

typedef struct {
    CRITICAL_SECTION lock;
    UBaseType_t      len, size, head, count;
    uint8_t         *data;
} queue_t;

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size)
{
    queue_t *q = calloc(1, sizeof(*q));
    if (q == NULL || (q->data = malloc((size_t)length * item_size)) == NULL) {
        free(q);
        return NULL;
    }
    InitializeCriticalSection(&q->lock);
    q->len = length;
    q->size = item_size;
    return q;
}

// Non-blocking (the firmware only uses wait = 0 for its queue).
BaseType_t xQueueSend(QueueHandle_t h, const void *item, TickType_t wait)
{
    (void)wait;
    queue_t *q = h;
    BaseType_t ok = pdFALSE;
    EnterCriticalSection(&q->lock);
    if (q->count < q->len) {
        memcpy(q->data + ((q->head + q->count) % q->len) * q->size, item, q->size);
        q->count++;
        ok = pdTRUE;
    }
    LeaveCriticalSection(&q->lock);
    return ok;
}

BaseType_t xQueueReceive(QueueHandle_t h, void *item, TickType_t wait)
{
    (void)wait;
    queue_t *q = h;
    BaseType_t ok = pdFALSE;
    EnterCriticalSection(&q->lock);
    if (q->count > 0) {
        memcpy(item, q->data + q->head * q->size, q->size);
        q->head = (q->head + 1) % q->len;
        q->count--;
        ok = pdTRUE;
    }
    LeaveCriticalSection(&q->lock);
    return ok;
}
