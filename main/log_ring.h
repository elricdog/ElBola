#pragma once
#include <stdbool.h>
#include <stddef.h>

/* RAM ring buffer of recent log lines (PSRAM), hooked into esp_log so the
 * web Logs page can review them without a serial connection. */
#define LOG_RING_LINES 256
#define LOG_RING_LINE_LEN 192

void log_ring_init(void); /* installs the esp_log hook; call early */

/* Copies up to `max` most recent lines (oldest first) into out[]. Returns the
 * number of lines written. Thread-safe. */
int log_ring_snapshot(char (*out)[LOG_RING_LINE_LEN], int max);

/* Drops all stored lines; returns how many were discarded. */
size_t log_ring_clear(void);