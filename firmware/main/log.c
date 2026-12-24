// Keeps the latest log output in memory, for the debug box on the web page.
#include "app.h"
#include <stdarg.h>
#include <stdio.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define SIZE 6144
static char s_ring[SIZE];
static uint32_t s_total; // characters ever written; the next one goes to s_total % SIZE
static SemaphoreHandle_t s_lock;

static int capture(const char *format, va_list args)
{
    static char line[200]; // guarded by the lock, to spare the stacks of the tasks that log
    va_list copy;
    va_copy(copy, args);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = vsnprintf(line, sizeof line, format, copy);
    if (n >= (int)sizeof line) { // cut short: keep lines separate
        n = sizeof line - 1;
        line[n - 1] = '\n';
    }
    for (int i = 0; i < n; i++) {
        char c = line[i];
        s_ring[s_total++ % SIZE] = c == '\n' || (c >= ' ' && c < 127) ? c : '?';
    }
    xSemaphoreGive(s_lock);
    va_end(copy);
    return vprintf(format, args);
}

void log_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    esp_log_set_vprintf(capture);
    esp_log_level_set("NimBLE", ESP_LOG_WARN); // otherwise it logs every notification
}

uint32_t log_read(uint32_t after, char *out, size_t size)
{
    size_t n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t oldest = s_total > SIZE ? s_total - SIZE : 0;
    if (after > s_total || after < oldest) { // from before a restart, or already overwritten
        after = oldest;
        if (oldest) while (after < s_total && s_ring[after++ % SIZE] != '\n') {} // skip the partial line
    }
    while (after < s_total && n < size - 1) out[n++] = s_ring[after++ % SIZE];
    if (after < s_total) // more to come: end on a whole line
        while (n && out[n - 1] != '\n') n--, after--;
    xSemaphoreGive(s_lock);
    out[n] = 0;
    return after;
}
