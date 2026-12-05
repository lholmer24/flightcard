/*
 * Flightcard - logging and platform shims.
 *
 * SPDX-License-Identifier: MIT
 */
#include "log.h"
#include "cli.h"
#include "platform.h"

#include <stdarg.h>
#include <stdio.h>

#ifndef FC_HOST_TEST
#include "hardware/sync.h"
#include "pico/stdlib.h"
#include "pico/time.h"

uint64_t fc_monotonic_ms(void)
{
    return to_ms_since_boot(get_absolute_time());
}

void fc_delay_ms(uint32_t ms)
{
    sleep_ms(ms);
}
#else
#include <time.h>

uint64_t fc_monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

void fc_delay_ms(uint32_t ms)
{
    (void)ms;
}
#endif

static fc_log_entry_t log_history[FC_LOG_HISTORY_LINES];
static size_t log_history_next;
static uint32_t log_history_total;

#ifndef FC_HOST_TEST
static spin_lock_t *log_history_lock;

void fc_log_init(void)
{
    if (log_history_lock == NULL) {
        log_history_lock = spin_lock_instance(spin_lock_claim_unused(true));
    }
}
#else
void fc_log_init(void) {}
#endif

static void log_history_append(uint32_t ms, const char *text)
{
    fc_log_init();
#ifndef FC_HOST_TEST
    uint32_t save = spin_lock_blocking(log_history_lock);
#endif
    fc_log_entry_t *entry = &log_history[log_history_next];
    entry->ms = ms;
    snprintf(entry->text, sizeof(entry->text), "%s", text);
    log_history_next = (log_history_next + 1) % FC_LOG_HISTORY_LINES;
    log_history_total++;
#ifndef FC_HOST_TEST
    spin_unlock(log_history_lock, save);
#endif
}

size_t fc_log_history_snapshot(fc_log_entry_t *out, size_t max)
{
    if (out == NULL || max == 0) return 0;

    fc_log_init();
#ifndef FC_HOST_TEST
    uint32_t save = spin_lock_blocking(log_history_lock);
#endif
    size_t available = log_history_total < FC_LOG_HISTORY_LINES
                       ? (size_t)log_history_total : FC_LOG_HISTORY_LINES;
    size_t count = available < max ? available : max;
    size_t start = (log_history_next + FC_LOG_HISTORY_LINES - count)
                   % FC_LOG_HISTORY_LINES;
    for (size_t i = 0; i < count; i++) {
        out[i] = log_history[(start + i) % FC_LOG_HISTORY_LINES];
    }
#ifndef FC_HOST_TEST
    spin_unlock(log_history_lock, save);
#endif
    return count;
}

void fc_log(const char *fmt, ...)
{
    uint64_t ms = fc_monotonic_ms();
    char text[FC_LOG_TEXT_MAX];
    va_list ap;
    va_start(ap, fmt);
    va_list ap_ring;
    va_copy(ap_ring, ap);
    vsnprintf(text, sizeof(text), fmt, ap_ring);
    va_end(ap_ring);

    log_history_append((uint32_t)ms, text);

#ifndef FC_HOST_TEST
    /* Move async log output off a line that is being edited, then restore it. */
    bool restore_line = cli_line_suspend();
#endif

    printf("[%lu.%03lu] ", (unsigned long)(ms / 1000u),
           (unsigned long)(ms % 1000u));
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");

#ifndef FC_HOST_TEST
    if (restore_line) cli_line_resume();
#endif
}

void fc_log_hexdump(const void *data, unsigned len)
{
    const uint8_t *p = (const uint8_t *)data;
    for (unsigned i = 0; i < len; i++) {
        if ((i % 16) == 0) printf("%04x: ", i);
        printf("%02x ", p[i]);
        if ((i % 16) == 15) printf("\n");
    }
    if ((len % 16) != 0) printf("\n");
}
