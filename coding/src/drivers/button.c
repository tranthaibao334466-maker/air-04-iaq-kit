/*
 * button.c - BOOT button hold detection (polled, no interrupt).
 */
#include "button.h"
#include "app_config.h"

#include "driver/gpio.h"
#include "esp_timer.h"

static bool s_armed;        /* GPIO0 seen HIGH after boot */
static bool s_down;
static bool s_fired;
static int64_t s_t_down_us;

void button_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << APP_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        /* DevKit already has an external pull-up on GPIO0 [UNCITED: board
         * schematic not in references/]; the internal 45 kOhm is a backup. */
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
}

button_state_t button_poll(uint32_t hold_ms, uint32_t *held_ms)
{
    int level = gpio_get_level(APP_BUTTON_GPIO);   /* 0 = pressed */
    int64_t now = esp_timer_get_time();

    if (level == 1) {
        /* Release: a short press that did not fire is a click. The 20 ms
         * poll period also debounces (contact bounce is a few ms). */
        bool click = s_armed && s_down && !s_fired &&
                     (now - s_t_down_us) / 1000 < BTN_CLICK_MAX_MS;
        s_armed = true;
        s_down = false;
        s_fired = false;
        *held_ms = 0;
        return click ? BTN_CLICK : BTN_IDLE;
    }
    if (!s_armed) {
        *held_ms = 0;
        return BTN_IDLE;
    }
    if (!s_down) {
        s_down = true;
        s_t_down_us = now;
    }
    *held_ms = (uint32_t)((now - s_t_down_us) / 1000);
    if (s_fired) {
        return BTN_IDLE;            /* wait for release before next press */
    }
    if (*held_ms >= hold_ms) {
        s_fired = true;
        return BTN_FIRED;
    }
    return BTN_HOLDING;
}

