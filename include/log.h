/*
 * Flightcard - serial logging with a monotonic timestamp.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef FC_LOG_H
#define FC_LOG_H

#include <stddef.h>
#include <stdint.h>

#define FC_LOG_HISTORY_LINES 16
#define FC_LOG_TEXT_MAX 56

typedef struct {
    uint32_t ms;
    char text[FC_LOG_TEXT_MAX];
} fc_log_entry_t;

void fc_log_init(void);
void fc_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void fc_log_hexdump(const void *data, unsigned len);

/* Copy the newest entries, oldest first. Returns the number written. */
size_t fc_log_history_snapshot(fc_log_entry_t *out, size_t max);

#define LOG_I(...) fc_log("I " __VA_ARGS__)
#define LOG_W(...) fc_log("W " __VA_ARGS__)
#define LOG_E(...) fc_log("E " __VA_ARGS__)

#endif /* FC_LOG_H */
