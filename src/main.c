/*
 * Flightcard - application entry point and task scheduling.
 *
 * SPDX-License-Identifier: MIT
 */
#include "clock.h"
#include "cli.h"
#include "config_store.h"
#include "demo.h"
#include "display.h"
#include "log.h"
#include "net.h"
#include "platform.h"
#include "ui.h"
#include "fc_config.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"

#include "hardware/gpio.h"
#include "hardware/watchdog.h"
#include "pico/stdlib.h"

#include <stdio.h>

#define DISPLAY_STACK_WORDS (12 * 1024 / 4)
#define NET_STACK_WORDS     (16 * 1024 / 4)
#define SUPER_STACK_WORDS   (2 * 1024 / 4)

#define PIN_BUTTON_A 12
#define PIN_BUTTON_B 13
#define PIN_BUTTON_X 14
#define PIN_BUTTON_Y 15

#define BUTTON_DEBOUNCE_MS 40u
#define BRIGHTNESS_STEP 0.05f
#define BRIGHTNESS_MIN_STEP 1
#define BRIGHTNESS_MAX_STEP 10

typedef struct {
    uint8_t pin;
    bool down;
    uint32_t changed_ms;
} button_t;

static button_t button_a = { .pin = PIN_BUTTON_A };
static button_t button_b = { .pin = PIN_BUTTON_B };
static button_t button_x = { .pin = PIN_BUTTON_X };
static button_t button_y = { .pin = PIN_BUTTON_Y };

static TaskHandle_t display_handle;
static TaskHandle_t net_handle;
static TaskHandle_t super_handle;
static volatile uint32_t display_heartbeat;

static void display_task(void *arg);
static void supervisor_task(void *arg);

static void button_init(button_t *button)
{
    gpio_init(button->pin);
    gpio_set_dir(button->pin, GPIO_IN);
    gpio_pull_up(button->pin);
    button->down = !gpio_get(button->pin);
    button->changed_ms = (uint32_t)fc_monotonic_ms();
}

/* Returns true once for each debounced press (buttons are active low). */
static bool button_press_event(button_t *button, uint32_t now)
{
    bool raw = !gpio_get(button->pin);
    if (raw == button->down) {
        button->changed_ms = now;
        return false;
    }
    if ((uint32_t)(now - button->changed_ms) < BUTTON_DEBOUNCE_MS) {
        return false;
    }
    button->down = raw;
    button->changed_ms = now;
    return raw;
}

static int brightness_index(float brightness)
{
    return (int)(brightness / BRIGHTNESS_STEP + 0.5f);
}

static void adjust_brightness(float *brightness, int direction)
{
    int current = brightness_index(*brightness);
    int step = current + direction;
    if (step < BRIGHTNESS_MIN_STEP) step = BRIGHTNESS_MIN_STEP;
    if (step > BRIGHTNESS_MAX_STEP) step = BRIGHTNESS_MAX_STEP;
    if (step == current) return;

    float value = (float)step * BRIGHTNESS_STEP;
    *brightness = value;
    display_set_backlight(value);
    config_store_mutable()->fixed_brightness = value;
    if (!config_store_save()) LOG_E("brightness: save failed");
    LOG_I("brightness: %.2f", (double)value);
}

static void toggle_palette(int *palette)
{
    *palette = (*palette == FC_PALETTE_AMBER) ? FC_PALETTE_CABIN
                                              : FC_PALETTE_AMBER;
    ui_set_palette(*palette);
    config_store_mutable()->palette = (uint8_t)*palette;
    if (!config_store_save()) LOG_E("palette: save failed");
    LOG_I("palette: %s", *palette == FC_PALETTE_AMBER ? "amber" : "cabin");
}

static const char *wifi_state_name(int state)
{
    switch (state) {
    case 0: return "down";
    case 1: return "join";
    case 2: return "up";
    default: return "?";
    }
}

static const char *net_phase_name(int phase)
{
    switch (phase) {
    case 0: return "idle";
    case 1: return "wifi";
    case 2: return "ntp";
    case 3: return "feed";
    case 4: return "https";
    default: return "?";
    }
}

static void update_network_debug(void)
{
    char status[80];
    snprintf(status, sizeof(status), "wifi:%s net:%s clk:%s hb:%lu",
             wifi_state_name(g_wifi_state), net_phase_name(g_net_phase),
             clock_is_valid() ? "ok" : "no",
             (unsigned long)g_net_heartbeat);
    ui_update_debug(status);
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
    (void)task;
    printf("FATAL: stack overflow in %s\n", name ? name : "?");
    for (;;) tight_loop_contents();
}

void vApplicationMallocFailedHook(void)
{
    printf("FATAL: FreeRTOS malloc failed\n");
    for (;;) tight_loop_contents();
}

static void display_task(void *arg)
{
    (void)arg;
    LOG_I("display task started on core %u",
          (unsigned)portGET_CORE_ID());

    const config_t *cfg = config_store_get();
    bool demo = cfg->demo_mode != 0;
    uint32_t last_seq = 0;
    bool card_active = false;
    uint32_t card_ms = 0;
    int palette = (cfg->palette == FC_PALETTE_AMBER) ? FC_PALETTE_AMBER
                                                     : FC_PALETTE_CABIN;
    ui_set_palette(palette);

    float brightness = cfg->fixed_brightness;
    if (brightness < 0.0f || brightness > 1.0f) brightness = 0.40f;
    display_set_backlight(brightness);

    uint32_t demo_phase_ms = (uint32_t)fc_monotonic_ms();
    unsigned demo_index = 0;
    bool demo_showing_card = false;
    bool network_debug = false;
    uint32_t network_debug_ms = 0;

    watchdog_enable(8000, false);

    for (;;) {
        display_heartbeat++;
        uint32_t now = (uint32_t)fc_monotonic_ms();

        if (button_press_event(&button_a, now)) {
            adjust_brightness(&brightness, 1);
        }
        if (button_press_event(&button_b, now)) {
            adjust_brightness(&brightness, -1);
        }
        if (button_press_event(&button_x, now)) {
            toggle_palette(&palette);
        }
        if (button_press_event(&button_y, now)) {
            network_debug = !network_debug;
            ui_show_debug(network_debug);
            if (network_debug) {
                update_network_debug();
                network_debug_ms = now;
            }
            LOG_I("display: network debug %s", network_debug ? "on" : "off");
        }
        if (network_debug && (uint32_t)(now - network_debug_ms) >= 500u) {
            network_debug_ms = now;
            update_network_debug();
        }

        if (demo) {
            if ((uint32_t)(now - demo_phase_ms) >= 6000u) {
                demo_phase_ms = now;
                if (demo_showing_card) {
                    ui_show_clock();
                    demo_showing_card = false;
                } else {
                    ui_show_card(fc_demo_card(demo_index++));
                    demo_showing_card = true;
                }
            }
            ui_update_clock();
        } else {
            card_msg_t msg;
            if (g_card_queue != NULL
                && xQueueReceive(g_card_queue, &msg, 0) == pdTRUE) {
                if (msg.sequence > last_seq) {
                    last_seq = msg.sequence;
                    if (msg.valid) {
                        ui_show_card(&msg);
                        card_active = true;
                        card_ms = now;
                    } else {
                        ui_show_clock();
                        card_active = false;
                    }
                }
            }

            if (card_active && (uint32_t)(now - card_ms) > 45000u) {
                LOG_I("card: stale for 45 s, returning to clock");
                ui_show_clock();
                card_active = false;
            }
            ui_update_clock();
        }

        cli_poll();
        display_poll();
        watchdog_update();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void supervisor_task(void *arg)
{
    (void)arg;
    uint32_t last_display = 0;
    uint32_t last_net = 0;
    uint32_t net_stale_since = 0;
    uint32_t last_report = (uint32_t)fc_monotonic_ms();

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        uint32_t now = (uint32_t)fc_monotonic_ms();
        uint32_t display_now = display_heartbeat;
        uint32_t net_now = g_net_heartbeat;

        if (display_now == last_display) {
            LOG_E("supervisor: display task heartbeat stopped");
        }
        last_display = display_now;

        if (!config_store_get()->demo_mode) {
            if (net_now == last_net) {
                if (net_stale_since == 0) net_stale_since = now;
                if ((uint32_t)(now - net_stale_since) > 300000u) {
                    LOG_E("supervisor: network task has been silent for 5 min; "
                          "clock/display continue");
                    net_stale_since = now; /* report once per 5 min */
                }
            } else {
                net_stale_since = 0;
            }
            last_net = net_now;
        }

        if ((uint32_t)(now - last_report) >= 60000u) {
            last_report = now;
            LOG_I("supervisor: heap %u free, display stack %u, net stack %u",
                  (unsigned)xPortGetFreeHeapSize(),
                  (unsigned)uxTaskGetStackHighWaterMark(display_handle),
                  (unsigned)uxTaskGetStackHighWaterMark(net_handle));
        }
    }
}

int main(void)
{
    stdio_init_all();
    sleep_ms(150);

    fc_log_init();
    button_init(&button_a);
    button_init(&button_b);
    button_init(&button_x);
    button_init(&button_y);

    config_store_init();
    const config_t *cfg = config_store_get();

    clock_init();
    clock_set_timezone(cfg->timezone);

    if (cfg->seed_epoch >= 1700000000u) {
        clock_set_utc(cfg->seed_epoch);
        LOG_I("clock: seeded from config (%lu)", (unsigned long)cfg->seed_epoch);
    }

    if (cfg->demo_mode) {
        uint32_t demo_epoch = 0;
        fc_demo_clock_epoch(&demo_epoch);
        clock_set_utc(demo_epoch);
        LOG_I("demo mode: network disabled");
    }

    display_init();
    ui_init();
    ui_set_palette(cfg->palette == FC_PALETTE_AMBER ? FC_PALETTE_AMBER
                                                  : FC_PALETTE_CABIN);
    ui_show_clock();
    display_set_backlight(cfg->fixed_brightness > 0.0f
                              ? cfg->fixed_brightness : 0.40f);

    g_card_queue = xQueueCreate(1, sizeof(card_msg_t));
    if (g_card_queue == NULL) {
        LOG_E("boot: could not create card queue");
    }

#if FC_SMP
    BaseType_t ok = xTaskCreateAffinitySet(display_task, "display",
                                           DISPLAY_STACK_WORDS, NULL, 5,
                                           1u << 0, &display_handle);
#else
    BaseType_t ok = xTaskCreate(display_task, "display", DISPLAY_STACK_WORDS,
                                NULL, 5, &display_handle);
#endif
    if (ok != pdPASS) LOG_E("boot: display task create failed");

    if (!cfg->demo_mode) {
#if FC_SMP
        ok = xTaskCreateAffinitySet(net_task, "net", NET_STACK_WORDS, NULL, 3,
                                    1u << 1, &net_handle);
#else
        ok = xTaskCreate(net_task, "net", NET_STACK_WORDS, NULL, 3, &net_handle);
#endif
        if (ok != pdPASS) LOG_E("boot: net task create failed");
    }

#if FC_SMP
    ok = xTaskCreateAffinitySet(supervisor_task, "super", SUPER_STACK_WORDS,
                                NULL, 1, 1u << 0, &super_handle);
#else
    ok = xTaskCreate(supervisor_task, "super", SUPER_STACK_WORDS, NULL, 1,
                     &super_handle);
#endif
    if (ok != pdPASS) LOG_E("boot: supervisor create failed");

    LOG_I("boot: clock visible, starting scheduler");
    vTaskStartScheduler();

    /* Should never return. */
    for (;;) tight_loop_contents();
}
