/*
 * lab_mgr.c - Active lab session state and overnight 8-hour schedule.
 */
#include "lab_mgr.h"
#include "app_config.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "sensor_mgr.h"
#include "ui.h"
#include "webserial.h"

#if APP_WEBSERIAL_PROTO
static const char *TAG = "lab";
#endif

static char s_lab[8];
static int64_t s_lab_start_us;
#if APP_WEBSERIAL_PROTO
static int s_night_seg;           /* 1..NIGHT_SEGMENTS while NIGHT lab runs, else 0 */
#endif

int64_t lab_mgr_now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

const char *lab_mgr_current(void)
{
    return s_lab;
}

int64_t lab_mgr_elapsed_ms(void)
{
    return s_lab[0] ? (esp_timer_get_time() - s_lab_start_us) / 1000 : -1;
}

bool lab_mgr_start(const char *id)
{
#if APP_WEBSERIAL_PROTO
    const char *tag = NULL;
    if (id && strcmp(id, "DOOR") == 0)  tag = "L1";
    if (id && strcmp(id, "YEAST") == 0) tag = "L2";
    if (id && strcmp(id, "DUST") == 0)  tag = "L3";
    if (id && strcmp(id, "FREE") == 0)  tag = "FREE";
    if (id && strcmp(id, "NIGHT") == 0) tag = "8H";
    if (tag == NULL) {
        return false;
    }
    if (s_lab[0]) {   /* restart: close the previous lab first */
        ws_send_event(lab_mgr_now_ms(), lab_mgr_elapsed_ms(), "STOP");
    }
    snprintf(s_lab, sizeof(s_lab), "%s", id);
    s_lab_start_us = esp_timer_get_time();
    s_night_seg = (strcmp(s_lab, "NIGHT") == 0) ? 1 : 0;
    ui_set_tag(tag);
    ESP_LOGI(TAG, "lab %s started", s_lab);
    ws_send_event(lab_mgr_now_ms(), 0, "START");
    return true;
#else
    (void)id;
    return false;
#endif
}

void lab_mgr_stop(void)
{
#if APP_WEBSERIAL_PROTO
    if (s_lab[0]) {
        ws_send_event(lab_mgr_now_ms(), lab_mgr_elapsed_ms(), "STOP");
    }
    s_lab[0] = '\0';
    s_night_seg = 0;
    ui_set_tag(NULL);
#endif
}

void lab_mgr_poll_night(void)
{
#if APP_WEBSERIAL_PROTO
    if (s_night_seg <= 0 || strcmp(s_lab, "NIGHT") != 0) {
        return;
    }
    int64_t elapsed_s = (esp_timer_get_time() - s_lab_start_us) / 1000000;
    if (elapsed_s >= (int64_t)NIGHT_SEGMENTS * NIGHT_SEGMENT_S) {
        ESP_LOGI(TAG, "NIGHT %d segments complete, auto-stopping lab", NIGHT_SEGMENTS);
        ws_send_event(lab_mgr_now_ms(), lab_mgr_elapsed_ms(), "STOP");
        s_lab[0] = '\0';
        s_night_seg = 0;
        ui_set_tag(NULL);
        sensor_mgr_redraw();
        return;
    }
    if (elapsed_s >= (int64_t)s_night_seg * NIGHT_SEGMENT_S) {
        s_night_seg = (int)(elapsed_s / NIGHT_SEGMENT_S) + 1;
        ESP_LOGI(TAG, "NIGHT boundary -> segment %d/%d", s_night_seg, NIGHT_SEGMENTS);
        esp_err_t err = sensor_mgr_soft_reset();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "NIGHT segment %d soft_reset_sensors returned %s",
                     s_night_seg, esp_err_to_name(err));
        }
        ws_send_event(lab_mgr_now_ms(), lab_mgr_elapsed_ms(), "HOUR_RESET");
        sensor_mgr_redraw();
    }
#endif
}
