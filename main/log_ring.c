#include "log_ring.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static char (*s_lines)[LOG_RING_LINE_LEN];
static SemaphoreHandle_t s_mx;
static int s_head;            /* next write slot */
static size_t s_count;        /* lines stored (<= LOG_RING_LINES) */
static vprintf_like_t s_prev; /* previous esp_log output (UART) */

static int log_ring_vprintf(const char *fmt, va_list args);

void log_ring_init(void) {
    if (s_lines) return;
    s_lines = heap_caps_calloc(LOG_RING_LINES, LOG_RING_LINE_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_lines) { ESP_LOGE("log_ring", "sense PSRAM per l'anell de logs"); return; }
    s_mx = xSemaphoreCreateMutex();
    s_prev = esp_log_set_vprintf(log_ring_vprintf);
}

/* Hook: store a copy of the formatted line, then forward to the old output. */
static int log_ring_vprintf(const char *fmt, va_list args) {
    if (s_lines && s_mx) {
        char tmp[LOG_RING_LINE_LEN];
        vsnprintf(tmp, sizeof(tmp), fmt, args);
        tmp[sizeof(tmp) - 1] = '\0';
        /* Strip the trailing newline so lines stay clean in the ring. */
        size_t n = strlen(tmp);
        while (n && (tmp[n - 1] == '\n' || tmp[n - 1] == '\r')) tmp[--n] = '\0';
        if (xSemaphoreTake(s_mx, pdMS_TO_TICKS(50)) == pdTRUE) {
            strncpy(s_lines[s_head], tmp, LOG_RING_LINE_LEN - 1);
            s_lines[s_head][LOG_RING_LINE_LEN - 1] = '\0';
            s_head = (s_head + 1) % LOG_RING_LINES;
            if (s_count < LOG_RING_LINES) s_count++;
            xSemaphoreGive(s_mx);
        }
    }
    va_list copy;
    va_copy(copy, args);
    int r = s_prev ? s_prev(fmt, copy) : 0;
    va_end(copy);
    return r;
}

int log_ring_snapshot(char (*out)[LOG_RING_LINE_LEN], int max) {
    if (!s_lines || !s_mx || max <= 0) return 0;
    if (xSemaphoreTake(s_mx, pdMS_TO_TICKS(100)) != pdTRUE) return 0;
    size_t start = (s_count < LOG_RING_LINES) ? 0 : s_head; /* oldest line */
    int n = max < (int)s_count ? max : (int)s_count;
    for (int i = 0; i < n; i++) {
        strncpy(out[i], s_lines[(start + i) % LOG_RING_LINES], LOG_RING_LINE_LEN);
        out[i][LOG_RING_LINE_LEN - 1] = '\0';
    }
    xSemaphoreGive(s_mx);
    return n;
}

size_t log_ring_clear(void) {
    if (!s_lines || !s_mx) return 0;
    if (xSemaphoreTake(s_mx, pdMS_TO_TICKS(50)) != pdTRUE) return 0;
    size_t n = s_count;
    s_head = 0;
    s_count = 0;
    xSemaphoreGive(s_mx);
    return n;
}