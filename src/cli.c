/*
 * Flightcard - CLI parser and USB CDC polling.
 *
 * SPDX-License-Identifier: MIT
 */
#include "cli.h"
#include "config_store.h"
#include "log.h"
#include "timezone.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef FC_HOST_TEST
#include "clock.h"
#include "display.h"
#include "hardware/watchdog.h"
#include "net.h"
#include "pico/async_context_freertos.h"
#include "pico/cyw43_arch.h"
#include "pico/stdio_usb.h"
#include "pico/stdlib.h"
#include "task.h"
#endif

static void append(char *out, size_t cap, const char *fmt, ...)
{
    if (out == NULL || cap == 0) return;
    size_t used = strlen(out);
    if (used + 1 >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out + used, cap - used, fmt, ap);
    va_end(ap);
}

static bool parse_float(const char *s, float *out)
{
    if (s == NULL || *s == '\0') return false;
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s || *end != '\0' || !isfinite(v)) return false;
    *out = (float)v;
    return true;
}

static bool parse_uint(const char *s, unsigned long *out)
{
    if (s == NULL || *s == '\0') return false;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (end == s || *end != '\0') return false;
    *out = v;
    return true;
}

static const char *palette_name(int p)
{
    switch (p) {
    case FC_PALETTE_AMBER: return "amber";
    default: return "cabin";
    }
}

static void show_config(const config_t *c, char *out, size_t cap)
{
    append(out, cap, "ssid: %s\n", c->wifi_ssid[0] ? c->wifi_ssid : "(unset)");
    append(out, cap, "password: %s\n", c->wifi_password[0] ? "********" : "(unset)");
    append(out, cap, "home: %.6f, %.6f\n", (double)c->home_lat, (double)c->home_lon);
    append(out, cap, "radius: %.2f km\n", (double)c->radius_km);
    append(out, cap, "ceiling: %.0f ft\n", (double)c->max_alt_ft);
    append(out, cap, "poll: %u s\n", (unsigned)c->poll_seconds);
    append(out, cap, "timezone: %s\n", c->timezone);
    append(out, cap, "palette: %s\n", palette_name(c->palette));
    append(out, cap, "brightness: %.2f\n", (double)c->fixed_brightness);
    append(out, cap, "demo: %u\n", (unsigned)c->demo_mode);
    append(out, cap, "wifi_power_save: %u\n", (unsigned)c->wifi_power_save);
    append(out, cap, "seed_epoch: %lu\n", (unsigned long)c->seed_epoch);
}

static void show_help(char *out, size_t cap)
{
    append(out, cap,
           "Flightcard commands:\n"
           "  help\n"
           "  show                   (also net/clock state)\n"
           "  tasks                  (task states / async lock holder)\n"
           "  test display           (colour bars; hardware check)\n"
           "  set wifi <ssid> <password>\n"
           "  set ssid <ssid with spaces>\n"
           "  set password <password with spaces>\n"
           "  set home <lat> <lon>\n"
           "  set radius <km>\n"
           "  set ceiling <ft>\n"
           "  set poll <seconds>\n"
           "  set tz <Area/City|UTC+01:00|+5.5>\n"
           "  set palette <cabin|amber>\n"
           "  set brightness <0..1>\n"
           "  set demo <0|1>\n"
           "  set wifi_power_save <0|1>\n"
           "  save\n"
           "  quit                   (leave the interactive CLI)\n"
           "  reboot\n");
}

cli_action_t cli_execute(config_t *cfg, const char *line,
                         char *out, size_t cap)
{
    if (out != NULL && cap > 0) out[0] = '\0';
    if (cfg == NULL || line == NULL) return CLI_ACTION_NONE;

    char copy[192] = {0};
    size_t n = 0;
    while (*line && n + 1 < sizeof(copy)) {
        char ch = *line++;
        if (ch == '\r' || ch == '\n') break;
        copy[n++] = ch;
    }
    copy[n] = '\0';

    char *cmd = strtok(copy, " \t");
    if (cmd == NULL) return CLI_ACTION_NONE;

    if (strcasecmp(cmd, "help") == 0) {
        show_help(out, cap);
        return CLI_ACTION_NONE;
    }
#ifndef FC_HOST_TEST
    if (strcasecmp(cmd, "tasks") == 0) {
        TaskStatus_t status[16];
        UBaseType_t count = uxTaskGetSystemState(status, 16, NULL);
        async_context_freertos_t *ac =
            (async_context_freertos_t *)cyw43_arch_async_context();
        TaskHandle_t holder = NULL;
        if (ac != NULL && ac->lock_mutex != NULL) {
            holder = (TaskHandle_t)xSemaphoreGetMutexHolder(ac->lock_mutex);
        }
        append(out, cap, "tasks: %u, async lock holder: %s\n",
               (unsigned)count, pcTaskGetName(holder));
        for (UBaseType_t i = 0; i < count; i++) {
#if FC_SMP
            append(out, cap, "  %-20s state=%u prio=%u aff=0x%x hwm=%u\n",
                   status[i].pcTaskName, (unsigned)status[i].eCurrentState,
                   (unsigned)status[i].uxCurrentPriority,
                   (unsigned)status[i].uxCoreAffinityMask,
                   (unsigned)status[i].usStackHighWaterMark);
#else
            append(out, cap, "  %-20s state=%u prio=%u hwm=%u\n",
                   status[i].pcTaskName, (unsigned)status[i].eCurrentState,
                   (unsigned)status[i].uxCurrentPriority,
                   (unsigned)status[i].usStackHighWaterMark);
#endif
        }
        return CLI_ACTION_NONE;
    }
    if (strcasecmp(cmd, "test") == 0) {
        char *what = strtok(NULL, " \t");
        if (what != NULL && strcasecmp(what, "display") == 0) {
            append(out, cap, "display test: red green blue white black...\n");
            for (int i = 0; i < 4; i++) display_test_pattern();
            append(out, cap, "display test done\n");
            return CLI_ACTION_NONE;
        }
        append(out, cap, "usage: test display\n");
        return CLI_ACTION_NONE;
    }
#endif
    if (strcasecmp(cmd, "show") == 0) {
        show_config(cfg, out, cap);
#ifndef FC_HOST_TEST
        append(out, cap, "wifi_state: %d\nnet_phase: %d\nnet_heartbeat: %lu\n"
               "clock_valid: %d\nclock_utc: %lu\n",
               g_wifi_state, g_net_phase, (unsigned long)g_net_heartbeat,
               clock_is_valid() ? 1 : 0, (unsigned long)clock_now_utc());
#endif
        return CLI_ACTION_NONE;
    }
    if (strcasecmp(cmd, "save") == 0) {
        append(out, cap, "saving configuration...\n");
        return CLI_ACTION_SAVE;
    }
    if (strcasecmp(cmd, "quit") == 0 || strcasecmp(cmd, "exit") == 0) {
        append(out, cap,
               "bye - close the terminal (Ctrl-A K in screen), then reconnect "
               "to resume\n");
        return CLI_ACTION_QUIT;
    }
    if (strcasecmp(cmd, "reboot") == 0) {
        append(out, cap, "rebooting...\n");
        return CLI_ACTION_REBOOT;
    }
    if (strcasecmp(cmd, "set") != 0) {
        append(out, cap, "error: unknown command '%s' (try help)\n", cmd);
        return CLI_ACTION_NONE;
    }

    char *key = strtok(NULL, " \t");
    if (key == NULL) {
        append(out, cap, "error: set needs a key\n");
        return CLI_ACTION_NONE;
    }

    if (strcasecmp(key, "wifi") == 0) {
        char *ssid = strtok(NULL, " \t");
        char *password = strtok(NULL, " \t");
        if (ssid == NULL) {
            append(out, cap, "error: set wifi <ssid> <password>\n");
            return CLI_ACTION_NONE;
        }
        snprintf(cfg->wifi_ssid, sizeof(cfg->wifi_ssid), "%s", ssid);
        snprintf(cfg->wifi_password, sizeof(cfg->wifi_password), "%s",
                 password ? password : "");
        append(out, cap, "wifi set (password hidden)\n");
        return CLI_ACTION_NONE;
    }

    char *rest = key + strlen(key) + 1;
    while (*rest == ' ' || *rest == '\t') rest++;

    if (strcasecmp(key, "ssid") == 0) {
        size_t n = strlen(rest);
        while (n > 0 && (rest[n - 1] == ' ' || rest[n - 1] == '\t')) n--;
        if (n >= sizeof(cfg->wifi_ssid)) {
            append(out, cap, "error: SSID too long\n");
            return CLI_ACTION_NONE;
        }
        memcpy(cfg->wifi_ssid, rest, n);
        cfg->wifi_ssid[n] = '\0';
        append(out, cap, "ssid set\n");
        return CLI_ACTION_NONE;
    }
    if (strcasecmp(key, "password") == 0) {
        size_t n = strlen(rest);
        while (n > 0 && (rest[n - 1] == ' ' || rest[n - 1] == '\t')) n--;
        if (n >= sizeof(cfg->wifi_password)) {
            append(out, cap, "error: password too long\n");
            return CLI_ACTION_NONE;
        }
        memcpy(cfg->wifi_password, rest, n);
        cfg->wifi_password[n] = '\0';
        append(out, cap, "password set (hidden)\n");
        return CLI_ACTION_NONE;
    }

    char *a = strtok(NULL, " \t");
    if (a == NULL) {
        append(out, cap, "error: set %s needs a value\n", key);
        return CLI_ACTION_NONE;
    }

    if (strcasecmp(key, "home") == 0) {
        char *b = strtok(NULL, " \t");
        float lat, lon;
        if (b == NULL || !parse_float(a, &lat) || !parse_float(b, &lon)
            || lat < -90.0f || lat > 90.0f || lon < -180.0f || lon > 180.0f) {
            append(out, cap, "error: set home <lat> <lon>\n");
            return CLI_ACTION_NONE;
        }
        cfg->home_lat = lat;
        cfg->home_lon = lon;
        append(out, cap, "home set\n");
        return CLI_ACTION_NONE;
    }

    if (strcasecmp(key, "radius") == 0) {
        float v;
        if (!parse_float(a, &v) || v <= 0.0f || v > 500.0f) {
            append(out, cap, "error: radius must be > 0 and <= 500 km\n");
            return CLI_ACTION_NONE;
        }
        cfg->radius_km = v;
        append(out, cap, "radius set\n");
        return CLI_ACTION_NONE;
    }
    if (strcasecmp(key, "ceiling") == 0) {
        float v;
        if (!parse_float(a, &v) || v < 0.0f || v > 60000.0f) {
            append(out, cap, "error: ceiling must be 0..60000 ft\n");
            return CLI_ACTION_NONE;
        }
        cfg->max_alt_ft = v;
        append(out, cap, "ceiling set\n");
        return CLI_ACTION_NONE;
    }
    if (strcasecmp(key, "poll") == 0) {
        unsigned long v;
        if (!parse_uint(a, &v) || v < 1 || v > 3600) {
            append(out, cap, "error: poll must be 1..3600 seconds\n");
            return CLI_ACTION_NONE;
        }
        cfg->poll_seconds = (uint16_t)v;
        append(out, cap, "poll set\n");
        return CLI_ACTION_NONE;
    }
    if (strcasecmp(key, "tz") == 0) {
        if (strlen(a) >= sizeof(cfg->timezone)) {
            append(out, cap, "error: timezone too long\n");
            return CLI_ACTION_NONE;
        }
        if (!fc_timezone_valid(a)) {
            append(out, cap,
                   "error: unrecognised timezone (use Area/City or UTC+HH:MM)\n");
            return CLI_ACTION_NONE;
        }
        snprintf(cfg->timezone, sizeof(cfg->timezone), "%s", a);
        append(out, cap, "timezone set\n");
        return CLI_ACTION_NONE;
    }
    if (strcasecmp(key, "palette") == 0) {
        if (strcasecmp(a, "cabin") == 0) cfg->palette = FC_PALETTE_CABIN;
        else if (strcasecmp(a, "amber") == 0) cfg->palette = FC_PALETTE_AMBER;
        else {
            append(out, cap, "error: palette must be cabin or amber\n");
            return CLI_ACTION_NONE;
        }
        append(out, cap, "palette set\n");
        return CLI_ACTION_NONE;
    }
    if (strcasecmp(key, "brightness") == 0) {
        float v;
        if (!parse_float(a, &v) || v < 0.0f || v > 1.0f) {
            append(out, cap, "error: brightness must be 0..1\n");
            return CLI_ACTION_NONE;
        }
        cfg->fixed_brightness = v;
        append(out, cap, "brightness set\n");
        return CLI_ACTION_NONE;
    }
    if (strcasecmp(key, "demo") == 0
        || strcasecmp(key, "wifi_power_save") == 0) {
        unsigned long v;
        if (!parse_uint(a, &v) || v > 1) {
            append(out, cap, "error: set %s <0|1>\n", key);
            return CLI_ACTION_NONE;
        }
        if (strcasecmp(key, "demo") == 0) cfg->demo_mode = (uint8_t)v;
        else cfg->wifi_power_save = (uint8_t)v;
        append(out, cap, "%s set\n", key);
        return CLI_ACTION_NONE;
    }

    append(out, cap, "error: unknown key '%s' (try help)\n", key);
    return CLI_ACTION_NONE;
}

#ifndef FC_HOST_TEST

#define CLI_LINE_MAX 192
#define CLI_HISTORY_MAX 8
#define CLI_PROMPT "fc> "

static char line_buf[CLI_LINE_MAX];
static size_t line_len;
static size_t line_cursor;
static bool line_active;
static bool usb_connected;
static bool cli_paused;

static char history[CLI_HISTORY_MAX][CLI_LINE_MAX];
static size_t history_head;
static size_t history_count;
static size_t history_pos;          /* 0 = current line, 1 = newest, ... */
static char history_draft[CLI_LINE_MAX];
static size_t history_draft_len;

enum { ESC_NONE = 0, ESC_SEEN, ESC_CSI, ESC_SS3 };
static int esc_state;
static int esc_param;
static bool swallow_lf;

void cli_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

static void line_render(void)
{
    cli_printf("\r\x1b[2K%s%.*s", CLI_PROMPT, (int)line_len, line_buf);
    if (line_len > line_cursor) {
        cli_printf("\x1b[%uD", (unsigned)(line_len - line_cursor));
    }
}

static void line_activate(void)
{
    line_active = true;
    line_render();
}

static void line_load(const char *text, size_t len)
{
    if (len >= CLI_LINE_MAX) len = CLI_LINE_MAX - 1;
    memcpy(line_buf, text, len);
    line_len = len;
    line_cursor = len;
    line_render();
}

static void line_clear(void)
{
    line_len = 0;
    line_cursor = 0;
    history_pos = 0;
}

static void history_add(const char *text, size_t len)
{
    if (len == 0 || len >= CLI_LINE_MAX) return;
    if (history_count > 0) {
        size_t last = (history_head + CLI_HISTORY_MAX - 1) % CLI_HISTORY_MAX;
        if (strlen(history[last]) == len
            && memcmp(history[last], text, len) == 0) {
            return;
        }
    }
    memcpy(history[history_head], text, len);
    history[history_head][len] = '\0';
    history_head = (history_head + 1) % CLI_HISTORY_MAX;
    if (history_count < CLI_HISTORY_MAX) history_count++;
}

static const char *history_entry(size_t pos)
{
    size_t index = (history_head + CLI_HISTORY_MAX - pos) % CLI_HISTORY_MAX;
    return history[index];
}

static void history_previous(void)
{
    if (history_pos >= history_count) return;
    if (history_pos == 0) {
        memcpy(history_draft, line_buf, line_len);
        history_draft_len = line_len;
    }
    history_pos++;
    const char *entry = history_entry(history_pos);
    line_load(entry, strlen(entry));
}

static void history_following(void)
{
    if (history_pos == 0) return;
    history_pos--;
    if (history_pos == 0) {
        line_load(history_draft, history_draft_len);
    } else {
        const char *entry = history_entry(history_pos);
        line_load(entry, strlen(entry));
    }
}

static void line_backspace(void)
{
    if (line_cursor == 0) return;
    memmove(line_buf + line_cursor - 1, line_buf + line_cursor,
            line_len - line_cursor);
    line_len--;
    line_cursor--;
    line_render();
}

static void line_delete(void)
{
    if (line_cursor >= line_len) return;
    memmove(line_buf + line_cursor, line_buf + line_cursor + 1,
            line_len - line_cursor - 1);
    line_len--;
    line_render();
}

static void line_delete_word(void)
{
    size_t start = line_cursor;
    while (start > 0 && isspace((unsigned char)line_buf[start - 1])) start--;
    while (start > 0 && !isspace((unsigned char)line_buf[start - 1])) start--;
    if (start == line_cursor) return;
    memmove(line_buf + start, line_buf + line_cursor,
            line_len - line_cursor);
    line_len -= line_cursor - start;
    line_cursor = start;
    line_render();
}

static void line_insert(char ch)
{
    if (line_len + 1 >= CLI_LINE_MAX) return;
    if (line_cursor == line_len) {
        line_buf[line_len++] = ch;
        line_cursor++;
        cli_printf("%c", ch);
    } else {
        memmove(line_buf + line_cursor + 1, line_buf + line_cursor,
                line_len - line_cursor);
        line_buf[line_cursor++] = ch;
        line_len++;
        line_render();
    }
}

static void line_submit(void)
{
    cli_printf("\n");
    line_active = false;
    line_buf[line_len] = '\0';
    history_add(line_buf, line_len);

    if (line_len > 0) {
        char out[1200];
        cli_action_t action = cli_execute(config_store_mutable(), line_buf,
                                          out, sizeof(out));
        if (out[0]) cli_printf("%s", out);
        if (action == CLI_ACTION_SAVE) {
            bool ok = config_store_save();
            cli_printf(ok ? "saved\n" : "save failed\n");
        } else if (action == CLI_ACTION_REBOOT) {
            cli_printf("rebooting\n");
            sleep_ms(100);
            watchdog_reboot(0, 0, 10);
            while (true) tight_loop_contents();
        } else if (action == CLI_ACTION_QUIT) {
            line_clear();
            line_active = false;
            cli_paused = true;
            return;
        }
    }

    line_clear();
    line_activate();
}

static void handle_escape(int ch)
{
    if (esc_state == ESC_SEEN) {
        if (ch == '[') {
            esc_state = ESC_CSI;
            esc_param = 0;
        } else if (ch == 'O') {
            esc_state = ESC_SS3;
        } else {
            esc_state = ESC_NONE;
        }
        return;
    }

    if (esc_state == ESC_CSI) {
        if (ch >= '0' && ch <= '9') {
            esc_param = esc_param * 10 + (ch - '0');
            return;
        }
        if (ch == ';') {
            esc_param = 0;
            return;
        }
        if (ch == 'A') {
            history_previous();
        } else if (ch == 'B') {
            history_following();
        } else if (ch == 'C') {
            if (line_cursor < line_len) line_cursor++;
            line_render();
        } else if (ch == 'D') {
            if (line_cursor > 0) line_cursor--;
            line_render();
        } else if (ch == 'H') {
            line_cursor = 0;
            line_render();
        } else if (ch == 'F') {
            line_cursor = line_len;
            line_render();
        } else if (ch == '~') {
            if (esc_param == 3) {
                line_delete();
            } else if (esc_param == 1) {
                line_cursor = 0;
                line_render();
            } else if (esc_param == 4) {
                line_cursor = line_len;
                line_render();
            }
        }
        esc_state = ESC_NONE;
        return;
    }

    if (esc_state == ESC_SS3) {
        if (ch == 'A') history_previous();
        else if (ch == 'B') history_following();
        else if (ch == 'C' && line_cursor < line_len) {
            line_cursor++;
            line_render();
        } else if (ch == 'D' && line_cursor > 0) {
            line_cursor--;
            line_render();
        }
        esc_state = ESC_NONE;
    }
}

bool cli_line_suspend(void)
{
    if (!line_active) return false;
    cli_printf("\r\x1b[2K");
    return true;
}

void cli_line_resume(void)
{
    if (line_active) line_render();
}

void cli_poll(void)
{
    bool connected = stdio_usb_connected();
    if (connected && !usb_connected) {
        line_clear();
        esc_state = ESC_NONE;
        swallow_lf = false;
        cli_paused = false;
        cli_printf("\nFlightcard CLI - type 'help' for commands\n");
        line_activate();
    }
    usb_connected = connected;

    for (int i = 0; i < 64; i++) {
        int ch = getchar_timeout_us(0);
        if (ch == PICO_ERROR_TIMEOUT) break;
        if (cli_paused) continue;

        if (swallow_lf) {
            swallow_lf = false;
            if (ch == '\n') continue;
        }
        if (esc_state != ESC_NONE) {
            handle_escape(ch);
            continue;
        }

        if (ch == '\r' || ch == '\n') {
            swallow_lf = (ch == '\r');
            line_submit();
        } else if (ch == 0x1B) {
            esc_state = ESC_SEEN;
        } else if (ch == 0x7F || ch == 0x08) {
            line_backspace();
        } else if (ch == 0x01) {
            line_cursor = 0;
            line_render();
        } else if (ch == 0x02) {
            if (line_cursor > 0) line_cursor--;
            line_render();
        } else if (ch == 0x03) {
            cli_printf("^C\n");
            line_clear();
            line_activate();
        } else if (ch == 0x04) {
            /* End of transmission is a no-op over CDC. */
        } else if (ch == 0x05) {
            line_cursor = line_len;
            line_render();
        } else if (ch == 0x06) {
            if (line_cursor < line_len) line_cursor++;
            line_render();
        } else if (ch == 0x0B) {
            line_len = line_cursor;
            line_render();
        } else if (ch == 0x0C) {
            cli_printf("\x1b[2J\x1b[H");
            line_activate();
        } else if (ch == 0x15) {
            line_clear();
            line_render();
        } else if (ch == 0x17) {
            line_delete_word();
        } else if (ch >= 32 && ch < 127) {
            if (!line_active) line_activate();
            line_insert((char)ch);
        }
    }
}

#else /* FC_HOST_TEST */

void cli_printf(const char *fmt, ...) { (void)fmt; }
void cli_poll(void) {}
bool cli_line_suspend(void) { return false; }
void cli_line_resume(void) {}
#endif
