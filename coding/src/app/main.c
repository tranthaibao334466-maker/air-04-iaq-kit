/*
 * main.c - Entry point, button polling and 20 ms FreeRTOS scheduler loop.
 *
 * [Tham khao] Learning exercise, design A (one shared I2C bus at 100 kHz)
 * + PMS7003 on UART2 (notes/week-05/esp32-pms7003-uart-connection.md).
 * All tunables live in config/app_config.h.
 *
 * Flow:
 *   boot -> button -> webserial -> sensor_mgr_init (PMS7003, I2C, OLED, SCD41)
 *   -> loop (20 ms cadence via vTaskDelayUntil):
 *      every 20 ms : BOOT button (short press = next page, hold = FRC),
 *                    at most one Web Serial command, NIGHT 8h schedule check
 *      every 1 s   : SCD41 data-ready poll -> CSV / Web / OLED
 *      every 5 s   : PMS7003 average -> Web / OLED
 *
 * All I2C traffic (SCD41 + OLED) stays inside this single task.
 */
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "app_config.h"
#include "button.h"
#include "ui.h"
#include "webserial.h"
#include "sensor_mgr.h"
#include "lab_mgr.h"
#include "cmd_handler.h"

#if APP_WEBSERIAL_PROTO
static const char *TAG = "app";
#endif

#define LOOP_MS 20

static void poll_button(void)
{
    static int last_shown = -1;
    uint32_t held = 0;
    button_state_t st = button_poll(FRC_HOLD_MS, &held);

    if (st == BTN_HOLDING) {
        /* A short press (page change) must not flash the FRC screen. */
        if (held < BTN_CLICK_MAX_MS) {
            return;
        }
        int left = (int)((FRC_HOLD_MS - held + 999) / 1000);
        if (left != last_shown) {           /* redraw only once per second */
            last_shown = left;
            sensor_mgr_set_countdown_shown(true);
            ui_show_countdown(left);
        }
    } else if (st == BTN_FIRED) {
        last_shown = -1;
        sensor_mgr_set_countdown_shown(false);
        char why[64];
        sensor_mgr_run_frc(FRC_TARGET_PPM, why, sizeof(why));
    } else if (st == BTN_CLICK) {
        ui_next_page();
        sensor_mgr_redraw();
    } else if (last_shown != -1) {          /* released early -> cancel */
        last_shown = -1;
        sensor_mgr_set_countdown_shown(false);
        sensor_mgr_redraw();
    }
}

void app_main(void)
{
    button_init();
#if APP_WEBSERIAL_PROTO
    if (webserial_init() != ESP_OK) {
        ESP_LOGE(TAG, "webserial init failed: web commands disabled");
    }
#endif
    sensor_mgr_init();

#if APP_CSV_LOG
    printf("t_s,co2_ppm,temp_c,rh_pct\n");
#endif
#if APP_WEBSERIAL_PROTO
    ws_send_hello(sensor_mgr_mode_name());
#endif

    /*
     * Sensor polls are scheduled on real time (esp_timer), not by counting
     * loop iterations: FRC (~4 s), MODE (0.5 s) and single shot (5 s) block
     * the loop, and counting iterations would then poll in a burst.
     */
    TickType_t last_wake = xTaskGetTickCount();
    int64_t last_poll_us = esp_timer_get_time();
    int64_t last_pm_us = last_poll_us;
    while (true) {
        poll_button();
        cmd_handler_poll();
        lab_mgr_poll_night();

        int64_t t_us = esp_timer_get_time();
        if (t_us - last_poll_us >= (int64_t)APP_POLL_MS * 1000) {
            last_poll_us = t_us;
            sensor_mgr_poll_co2();
        }
        /* After a long block (FRC) this fires once: the average then covers
         * the whole gap, which is still correct (pms_rx kept receiving). */
        if (t_us - last_pm_us >= (int64_t)PM_REPORT_MS * 1000) {
            last_pm_us = t_us;
            sensor_mgr_report_pm();
        }
        /* After a long blocking call, restart the cadence instead of
         * running many catch-up iterations back to back. */
        if (xTaskGetTickCount() - last_wake > pdMS_TO_TICKS(LOOP_MS)) {
            last_wake = xTaskGetTickCount();
        }
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(LOOP_MS));
    }
}
