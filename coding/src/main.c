/*
 * main.c - ESP32 + SCD41 + PMS7003 + SSD1306: CO2 / T / RH / PM on 3 OLED pages.
 *
 * [Tham khao] Learning exercise, design A (one shared I2C bus at 100 kHz)
 * + PMS7003 on UART2 (notes/week-05/esp32-pms7003-uart-connection.md).
 * All tunables live in app_config.h.
 *
 * Flow:
 *   boot -> PMS7003 UART2 + pms_rx task -> I2C bus + bus clear -> scan
 *   -> OLED init -> wait 1 s (SCD41 power-up, Table 7 p6) -> stop_periodic
 *   + 500 ms -> config (RAM only) -> start measurement -> loop:
 *      every 20 ms : poll BOOT button (short press = next page, hold = FRC)
 *      every 1 s   : get_data_ready -> read -> CSV + chart + screen
 *      every 5 s   : PM average from pms_rx -> "pm" message + screen
 *      every 20 ms : at most one web command line (webserial.c)
 *      3 I2C errors in a row -> bus clear + re-init both devices
 *
 * Web commands (APP_WEBSERIAL_PROTO, protocol in coding/web/README.md) are
 * executed here in the main loop, never in the UART RX task, so all I2C
 * traffic stays in one task.
 */
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "app_config.h"
#include "i2c_bus.h"
#include "scd41.h"
#include "pms7003.h"
#include "ssd1306.h"
#include "ui.h"
#include "button.h"
#include "webserial.h"

static const char *TAG = "app";

#define LOOP_MS 20

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_oled_dev;
static i2c_master_dev_handle_t s_scd_dev;

static int s_err_count;
static bool s_scd_running;        /* true once SCD41 measurement mode is active */
static int64_t s_last_scd_retry_us;
/* FRC countdown on screen: new readings must not draw over it. */
static bool s_countdown_shown;
static int64_t s_mode_start_us;   /* when the current measurement mode started */
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
static int s_single_shot_skip;    /* discard first 2 single shots (sec 3.10 p17) */
#else
/* Runtime mode (web command "MODE"). Boot default comes from SCD41_MODE. */
static bool s_low_power = (SCD41_MODE == SCD41_MODE_LOW_POWER_PERIODIC);
#endif

/*
 * Values read once in sensor_setup() while the sensor is idle. get_serial,
 * get_temp_offset and get_asc are idle-only commands (sec 3.5 p9), so the
 * STATUS command reports these cached copies instead of asking the sensor.
 */
static uint64_t s_serial;
static float s_offset_c = SCD41_TEMP_OFFSET_C;
static bool s_asc = SCD41_ASC_ENABLE;

/* Running lab (web command "LAB START <id>"). "" = no lab. */
static char s_lab[8];
static int64_t s_lab_start_us;
#if APP_WEBSERIAL_PROTO
static int s_night_seg;           /* 1..NIGHT_SEGMENTS while NIGHT lab runs, else 0 */
#endif

/* now_s: used by CSV log and single-shot mode only. */
__attribute__((unused)) static int64_t now_s(void) { return esp_timer_get_time() / 1000000; }
static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static int64_t lab_ms(void)
{
    return s_lab[0] ? (esp_timer_get_time() - s_lab_start_us) / 1000 : -1;
}

static const char *mode_name(void)
{
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
    return "single";
#else
    return s_low_power ? "lp" : "fast";
#endif
}

static int mode_period_s(void)
{
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
    return SCD41_SINGLE_SHOT_INTERVAL_S;
#else
    return s_low_power ? 30 : 5;   /* SCD41 DS Table 4 p4 */
#endif
}

/* ------------------------------------------------------------------ */
/* SCD41 setup: stop -> configure (idle-only commands) -> start         */
/* ------------------------------------------------------------------ */
static esp_err_t sensor_start_mode(void)
{
    esp_err_t err = ESP_OK;
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
    s_single_shot_skip = 2;   /* single shot: nothing to start */
#else
    err = s_low_power ? scd41_start_low_power_periodic() : scd41_start_periodic();
#endif
    s_scd_running = (err == ESP_OK);
    s_mode_start_us = esp_timer_get_time();
    return err;
}

static esp_err_t sensor_setup(void)
{
    s_scd_running = false;
    /*
     * After an ESP32-only reset the SCD41 may still be in periodic mode,
     * where config commands are not allowed (sec 3.5 p9). Stop it first.
     * A NACK here (sensor already idle) is expected and not an error.
     */
    if (scd41_stop_periodic() != ESP_OK) {
        ESP_LOGI(TAG, "stop_periodic NACK (sensor was idle) - ok");
    }

    uint64_t serial;
    esp_err_t err = scd41_get_serial(&serial);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SCD41 not responding: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "SCD41 serial 0x%012llX", (unsigned long long)serial);
    s_serial = serial;

    /* RAM settings, re-written on every boot (no EEPROM wear). */
    scd41_set_temp_offset(SCD41_TEMP_OFFSET_C);
    scd41_set_altitude(SCD41_ALTITUDE_M);
    scd41_set_asc(SCD41_ASC_ENABLE);
#if SCD41_PERSIST_SETTINGS
    scd41_persist_settings();   /* EEPROM >= 2000 cycles only! */
#endif
    float off = 0;
    bool asc = false;
    if (scd41_get_temp_offset(&off) == ESP_OK && scd41_get_asc(&asc) == ESP_OK) {
        ESP_LOGI(TAG, "temp offset %.2f C, ASC %s, altitude %d m",
                 off, asc ? "on" : "off", SCD41_ALTITUDE_M);
        s_offset_c = off;
        s_asc = asc;
    }
    return sensor_start_mode();
}

/* ------------------------------------------------------------------ */
/* Error handling and recovery                                         */
/* ------------------------------------------------------------------ */
static void recover_all(void)
{
    i2c_bus_recover(s_bus);
    ssd1306_init(s_oled_dev);
    sensor_setup();
    s_err_count = 0;
}

static void note_result(esp_err_t err)
{
    if (err == ESP_OK) {
        s_err_count = 0;
        return;
    }
    /* ESP_ERR_INVALID_RESPONSE = NACK or bus timeout */
    ESP_LOGW(TAG, "I2C error: %s (%d in a row)", esp_err_to_name(err), s_err_count + 1);
    if (++s_err_count >= APP_I2C_ERR_RESET_THRESHOLD) {
        ui_show_message("I2C LOI", "dang khoi dong lai bus", NULL);
        recover_all();
    }
}

#if APP_WEBSERIAL_PROTO
/*
 * Soft-reset both sensors without rebooting the ESP32 (keeps USB Web Serial alive).
 * Used at each 1-hour boundary in NIGHT mode and by the manual RESET command.
 * Blocks ~2.5 s total (PMS sleep + SCD41 stop/reinit/start).
 */
static esp_err_t soft_reset_sensors(void)
{
    ESP_LOGI(TAG, "soft-resetting sensors");
#if PMS_ENABLE
    if (pms7003_send_cmd(PMS7003_CMD_SLEEP, 0x0000) != ESP_OK) {   /* stop fan */
        ESP_LOGW(TAG, "PMS7003 sleep cmd failed");
    }
#endif
    s_scd_running = false;
    scd41_stop_periodic();                         /* + 500 ms wait inside */
    esp_err_t err = scd41_reinit();                /* + 20 ms wait inside */
    if (err == ESP_OK) {
        /* Log config errors but still start measurement so CO2 does not go dark for 1h. */
        if (scd41_set_temp_offset(SCD41_TEMP_OFFSET_C) != ESP_OK ||
            scd41_set_altitude(SCD41_ALTITUDE_M) != ESP_OK ||
            scd41_set_asc(SCD41_ASC_ENABLE) != ESP_OK) {
            ESP_LOGW(TAG, "SCD41 RAM config warning after reinit");
        }
        err = sensor_start_mode();
    } else {
        ESP_LOGW(TAG, "SCD41 reinit failed (%s), retrying start", esp_err_to_name(err));
        esp_err_t start_err = sensor_start_mode();
        if (start_err == ESP_OK) {
            err = ESP_OK;
        }
    }
    note_result(err);
#if PMS_ENABLE
    vTaskDelay(pdMS_TO_TICKS(PMS_RESET_SLEEP_MS));
    if (pms7003_send_cmd(PMS7003_CMD_SLEEP, 0x0001) != ESP_OK) {   /* wake fan */
        ESP_LOGW(TAG, "PMS7003 wake cmd failed");
    }
    pms7003_restart_warmup();                      /* discard first 30 s (DS p10) */
#endif
    return err;
}
#endif

/* ------------------------------------------------------------------ */
/* Measurement handling                                                */
/* ------------------------------------------------------------------ */
static void redraw(void)
{
    if (!s_countdown_shown) {
        note_result(ui_render());
    }
}

static void handle_measurement(const scd41_meas_t *m)
{
#if APP_CSV_LOG
    printf("%lld,%u,%.2f,%.2f\n", now_s(), m->co2_ppm, m->temp_c, m->rh_pct);
#endif
#if APP_WEBSERIAL_PROTO
    ws_send_data(now_ms(), lab_ms(), m);
#endif
    ui_set_co2(m);
    redraw();
}

/* Every PM_REPORT_MS: mean of the PMS7003 frames received meanwhile. */
static void report_pm(void)
{
    pms7003_avg_t a;
    pms7003_take(&a);
#if APP_WEBSERIAL_PROTO
    ws_send_pm(now_ms(), lab_ms(), &a);
#endif
    ui_set_pm(&a);
    redraw();
}

static void poll_sensor(void)
{
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
    static int64_t last_shot_s = -SCD41_SINGLE_SHOT_INTERVAL_S;
    if (now_s() - last_shot_s < SCD41_SINGLE_SHOT_INTERVAL_S) {
        return;
    }
    last_shot_s = now_s();
    /* Blocks 5 s (button not polled meanwhile). */
    esp_err_t err = scd41_measure_single_shot();
    if (err == ESP_OK) {
        scd41_meas_t m;
        err = scd41_read_measurement(&m);
        if (err == ESP_OK) {
            if (s_single_shot_skip > 0) {
                s_single_shot_skip--;
            } else {
                handle_measurement(&m);
            }
        }
    }
    note_result(err);
#else
    if (!s_scd_running) {
        /* Retry sensor_setup() with a 15 s backoff so a disconnected SCD41
         * does not starve PMS7003, buttons, or Web Serial commands. */
        int64_t now = esp_timer_get_time();
        if (now - s_last_scd_retry_us >= 15000000LL) {
            s_last_scd_retry_us = now;
            ESP_LOGW(TAG, "SCD41 idle, retrying sensor_setup()");
            note_result(sensor_setup());
        }
        return;
    }
    bool ready = false;
    esp_err_t err = scd41_get_data_ready(&ready);
    if (err == ESP_OK && ready) {
        scd41_meas_t m;
        err = scd41_read_measurement(&m);
        if (err == ESP_OK) {
            handle_measurement(&m);
        }
    }
    note_result(err);
#endif
}

/* ------------------------------------------------------------------ */
/* Forced recalibration (sec 3.7.1 p12)                                 */
/* ------------------------------------------------------------------ */
/*
 * Returns true on success. why (size why_len) receives a short ASCII
 * result text for the web ack. Blocks ~4-6 s (OLED messages + FRC).
 */
static bool run_frc(uint16_t target_ppm, char *why, size_t why_len)
{
    char l2[24], l3[24];
    int64_t run_s = (esp_timer_get_time() - s_mode_start_us) / 1000000;
    if (run_s < FRC_MIN_RUN_S) {
        snprintf(l2, sizeof(l2), "can chay >= %d s", FRC_MIN_RUN_S);
        snprintf(l3, sizeof(l3), "con %lld s nua", (long long)(FRC_MIN_RUN_S - run_s));
        snprintf(why, why_len, "FRC: can chay >= %d s, con %lld s",
                 FRC_MIN_RUN_S, (long long)(FRC_MIN_RUN_S - run_s));
        ui_show_message("CHUA FRC", l2, l3);
        vTaskDelay(pdMS_TO_TICKS(2500));
        redraw();
        return false;
    }

    bool ok = false;
    ui_show_message("FRC...", "dat o ngoai troi", "khong tho vao cam bien");
    scd41_stop_periodic();                 /* + 500 ms wait inside */
    int16_t corr = 0;
    esp_err_t err = scd41_forced_recalibration(target_ppm, &corr);
    if (err == ESP_OK) {
        ok = true;
        ESP_LOGI(TAG, "FRC ok, correction %d ppm", corr);
        snprintf(l2, sizeof(l2), "muc tieu %u ppm", target_ppm);
        snprintf(l3, sizeof(l3), "hieu chinh %+d ppm", corr);
        snprintf(why, why_len, "FRC ok: muc tieu %u ppm, hieu chinh %+d ppm", target_ppm, corr);
        ui_show_message("FRC OK", l2, l3);
    } else {
        ESP_LOGW(TAG, "FRC failed: %s", esp_err_to_name(err));
        snprintf(why, why_len, "FRC loi (0xFFFF/NACK), thu lai sau 3 phut");
        ui_show_message("FRC LOI", "0xFFFF / NACK", "thu lai sau 3 phut");
    }
    /* FRC history is stored by the sensor itself: no persist_settings. */
    note_result(sensor_start_mode());
    vTaskDelay(pdMS_TO_TICKS(3000));
    redraw();
    return ok;
}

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
            s_countdown_shown = true;
            ui_show_countdown(left);
        }
    } else if (st == BTN_FIRED) {
        last_shown = -1;
        s_countdown_shown = false;
        char why[64];
        run_frc(FRC_TARGET_PPM, why, sizeof(why));
    } else if (st == BTN_CLICK) {
        ui_next_page();
        redraw();
    } else if (last_shown != -1) {          /* released early -> cancel */
        last_shown = -1;
        s_countdown_shown = false;
        redraw();
    }
}

/* ------------------------------------------------------------------ */
/* Web commands: "<id> <CMD> [args]" (coding/web/README.md)             */
/* ------------------------------------------------------------------ */
#if APP_WEBSERIAL_PROTO
static void send_status(void)
{
    ws_status_t st = {
        .serial = s_serial,
        .mode = mode_name(),
        .period_s = mode_period_s(),
        .offset_c = s_offset_c,
        .asc = s_asc,
        .altitude_m = SCD41_ALTITUDE_M,
        .lab = s_lab,
        .lab_ms = lab_ms(),
        .run_s = (esp_timer_get_time() - s_mode_start_us) / 1000000,
    };
    pms7003_get_stats(&st.pm);
    ws_send_status(&st);
}

/* MARK codes: 1-10 chars of A-Z, 0-9, '_' (also safe for the 5x7 font). */
static bool valid_code(const char *c)
{
    size_t n = strlen(c);
    if (n == 0 || n > 10) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!(isupper((unsigned char)c[i]) || isdigit((unsigned char)c[i]) || c[i] == '_')) {
            return false;
        }
    }
    return true;
}

static void handle_command(char *line)
{
    char *save = NULL;
    char *tok_id = strtok_r(line, " ", &save);
    char *cmd = strtok_r(NULL, " ", &save);
    char *a1 = strtok_r(NULL, " ", &save);
    char *end = NULL;
    if (tok_id && strcmp(tok_id, WEBSERIAL_OVERFLOW_LINE) == 0) {
        ws_send_ack(-1, false, "lenh qua dai, bi bo qua");
        return;
    }
    long id_l = tok_id ? strtol(tok_id, &end, 10) : -1;
    int id = (id_l >= 0 && id_l <= 1000000000L) ? (int)id_l : -1;
    if (tok_id == NULL || *end != '\0' || id < 0 || cmd == NULL) {
        ws_send_ack(-1, false, "cu phap: <id> <CMD> [args]");
        return;
    }
    for (char *p = cmd; *p; p++) {
        *p = (char)toupper((unsigned char)*p);
    }
    if (a1) {
        for (char *p = a1; *p; p++) {
            *p = (char)toupper((unsigned char)*p);
        }
    }
    char *a2 = strtok_r(NULL, " ", &save);
    if (a2) {
        for (char *p = a2; *p; p++) {
            *p = (char)toupper((unsigned char)*p);
        }
    }

    if (strcmp(cmd, "PING") == 0) {
        ws_send_ack(id, true, "pong");

    } else if (strcmp(cmd, "STATUS") == 0) {
        send_status();
        ws_send_ack(id, true, "status");

    } else if (strcmp(cmd, "LAB") == 0 && a1 && strcmp(a1, "START") == 0) {
        const char *tag = NULL;
        if (a2 && strcmp(a2, "DOOR") == 0)  tag = "L1";
        if (a2 && strcmp(a2, "YEAST") == 0) tag = "L2";
        if (a2 && strcmp(a2, "DUST") == 0)  tag = "L3";
        if (a2 && strcmp(a2, "FREE") == 0)  tag = "FREE";
        if (a2 && strcmp(a2, "NIGHT") == 0) tag = "8H";
        if (tag == NULL) {
            ws_send_ack(id, false, "lab: DOOR | YEAST | DUST | FREE | NIGHT");
            return;
        }
        if (s_lab[0]) {   /* restart: close the previous lab first */
            ws_send_event(now_ms(), lab_ms(), "STOP");
        }
        snprintf(s_lab, sizeof(s_lab), "%s", a2);
        s_lab_start_us = esp_timer_get_time();
        s_night_seg = (strcmp(s_lab, "NIGHT") == 0) ? 1 : 0;
        ui_set_tag(tag);
        ESP_LOGI(TAG, "lab %s started", s_lab);
        ws_send_event(now_ms(), 0, "START");
        ws_send_ack(id, true, s_lab);
        redraw();

    } else if (strcmp(cmd, "LAB") == 0 && a1 && strcmp(a1, "STOP") == 0) {
        if (s_lab[0]) {
            ws_send_event(now_ms(), lab_ms(), "STOP");
        }
        s_lab[0] = '\0';
        s_night_seg = 0;
        ui_set_tag(NULL);
        ws_send_ack(id, true, "lab stopped");
        redraw();

    } else if (strcmp(cmd, "RESET") == 0) {
        esp_err_t err = soft_reset_sensors();
        ws_send_event(now_ms(), lab_ms(), "RESET");
        ws_send_ack(id, err == ESP_OK, err == ESP_OK ? "sensors reset" : "reset: loi SCD41 I2C");
        redraw();

    } else if (strcmp(cmd, "MARK") == 0) {
        if (a1 == NULL || !valid_code(a1)) {
            ws_send_ack(id, false, "MARK: 1-10 ky tu A-Z 0-9 _");
            return;
        }
        int64_t lm = lab_ms();
        ws_send_event(now_ms(), lm, a1);
        char l3[24];
        if (lm >= 0) {
            snprintf(l3, sizeof(l3), "t = %lld s", (long long)(lm / 1000));
        } else {
            snprintf(l3, sizeof(l3), "(chua bat dau lab)");
        }
        /* Stays until the next reading redraws the main screen (<= period). */
        ui_show_message("MOC", a1, l3);
        ws_send_ack(id, true, a1);

    } else if (strcmp(cmd, "MODE") == 0) {
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
        ws_send_ack(id, false, "MODE: firmware build o che do single shot");
#else
        bool want_lp;
        if (a1 && strcmp(a1, "FAST") == 0) {
            want_lp = false;
        } else if (a1 && strcmp(a1, "LP") == 0) {
            want_lp = true;
        } else {
            ws_send_ack(id, false, "MODE: FAST | LP");
            return;
        }
        if (want_lp != s_low_power) {
            scd41_stop_periodic();          /* + 500 ms wait inside */
            s_low_power = want_lp;
            esp_err_t err = sensor_start_mode();
            note_result(err);
            if (err != ESP_OK) {
                ws_send_ack(id, false, "MODE: loi I2C khi start");
                return;
            }
            ESP_LOGI(TAG, "mode -> %s", mode_name());
        }
        ws_send_ack(id, true, mode_name());
        send_status();
#endif

    } else if (strcmp(cmd, "FRC") == 0) {
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
        /* The 3-min-in-mode rule (sec 3.7.1 p12) is for continuous operation;
         * refuse rather than guess what it means between single shots. */
        ws_send_ack(id, false, "FRC: khong ho tro o che do single shot");
        return;
#endif
        long target = FRC_TARGET_PPM;
        if (a1) {
            target = strtol(a1, &end, 10);
            if (*end != '\0') {
                target = -1;
            }
        }
        if (target < FRC_TARGET_MIN_PPM || target > FRC_TARGET_MAX_PPM) {
            char m[48];
            snprintf(m, sizeof(m), "FRC: ppm trong %d-%d", FRC_TARGET_MIN_PPM, FRC_TARGET_MAX_PPM);
            ws_send_ack(id, false, m);
            return;
        }
        char why[64];
        bool ok = run_frc((uint16_t)target, why, sizeof(why));
        ws_send_ack(id, ok, why);

    /*
     * Later (not implemented): PMS7003 power/mode from the web, e.g.
     *   "PM SLEEP"   -> pms7003_send_cmd(PMS7003_CMD_SLEEP, 0x0000)
     *   "PM WAKE"    -> pms7003_send_cmd(PMS7003_CMD_SLEEP, 0x0001) + restart
     *                   the 30 s warm-up (DS Circuit Attentions 4 p10)
     *   "PM PASSIVE" -> pms7003_send_cmd(PMS7003_CMD_MODE, 0x0000) and send
     *                   PMS7003_CMD_READ once per PM_REPORT_MS in the main loop
     *   "PM ACTIVE"  -> pms7003_send_cmd(PMS7003_CMD_MODE, 0x0001)
     * Add one "else if (strcmp(cmd, "PM") == 0)" branch before the final
     * "else" below, a button in
     * web/index.html (data-proto) and the same command in web/js/sim.js.
     */
    } else {
        ws_send_ack(id, false, "lenh khong ho tro");
    }
}

static void poll_commands(void)
{
    char line[APP_CMD_MAX_LEN];
    if (webserial_get_line(line)) {
        handle_command(line);
    }
}

/*
 * Overnight 8-hour scheduler: while LAB START NIGHT is active, soft-reset both
 * sensors at each 1-hour boundary (1h..7h) and auto-stop the lab at 8h.
 */
static void poll_night_schedule(void)
{
    if (s_night_seg <= 0 || strcmp(s_lab, "NIGHT") != 0) {
        return;
    }
    int64_t elapsed_s = (esp_timer_get_time() - s_lab_start_us) / 1000000;
    if (elapsed_s >= (int64_t)NIGHT_SEGMENTS * NIGHT_SEGMENT_S) {
        ESP_LOGI(TAG, "NIGHT %d segments complete, auto-stopping lab", NIGHT_SEGMENTS);
        ws_send_event(now_ms(), lab_ms(), "STOP");
        s_lab[0] = '\0';
        s_night_seg = 0;
        ui_set_tag(NULL);
        redraw();
        return;
    }
    if (elapsed_s >= (int64_t)s_night_seg * NIGHT_SEGMENT_S) {
        s_night_seg = (int)(elapsed_s / NIGHT_SEGMENT_S) + 1;
        ESP_LOGI(TAG, "NIGHT boundary -> segment %d/%d", s_night_seg, NIGHT_SEGMENTS);
        esp_err_t err = soft_reset_sensors();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "NIGHT segment %d soft_reset_sensors returned %s", s_night_seg, esp_err_to_name(err));
        }
        ws_send_event(now_ms(), lab_ms(), "HOUR_RESET");
        redraw();
    }
}
#endif

// Tương tự như nhiệm vụ của hai hàm setup() và loop() trong Arduino IDE 
/* ------------------------------------------------------------------ */
void app_main(void)
{
    button_init();
#if APP_WEBSERIAL_PROTO
    if (webserial_init() != ESP_OK) {
        ESP_LOGE(TAG, "webserial init failed: web commands disabled");
    }
#endif
#if PMS_ENABLE
    /* Started first so the 30 s warm-up runs while the SCD41 starts up. */
    const pms7003_config_t pms_cfg = {
        .uart_port = PMS_UART_PORT,
        .tx_gpio = PMS_TX_GPIO,
        .rx_gpio = PMS_RX_GPIO,
        .baud = PMS_BAUD,
        .rx_buf_bytes = PMS_RX_BUF_BYTES,
        .warmup_s = PMS_WARMUP_S,
        .nodata_s = PMS_NODATA_S,
    };
    if (pms7003_init(&pms_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "PMS7003 init failed: PM shows \"--\" (st off)");
    }
#endif

    ESP_ERROR_CHECK(i2c_bus_init(&s_bus));
    i2c_bus_scan(s_bus);   /* expect 0x3C and 0x62 */
    ESP_ERROR_CHECK(i2c_bus_add(s_bus, OLED_I2C_ADDR, &s_oled_dev));
    ESP_ERROR_CHECK(i2c_bus_add(s_bus, SCD41_I2C_ADDR, &s_scd_dev));
    scd41_bind(s_scd_dev);

    if (ssd1306_init(s_oled_dev) == ESP_OK) {
        ui_show_message("IAQ", "SCD41 + PMS7003", "dang khoi dong...");
    }

    /* SCD41 needs up to 1000 ms after power-up (Table 7 p6). */
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (sensor_setup() != ESP_OK) {
        ui_show_message("SCD41?", "khong thay 0x62", "kiem tra day/pull-up");
    } else {
        redraw();
    }

#if APP_CSV_LOG
    printf("t_s,co2_ppm,temp_c,rh_pct\n");
#endif
#if APP_WEBSERIAL_PROTO
    ws_send_hello(mode_name());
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
#if APP_WEBSERIAL_PROTO
        poll_commands();
        poll_night_schedule();
#endif
        int64_t t_us = esp_timer_get_time();
        if (t_us - last_poll_us >= (int64_t)APP_POLL_MS * 1000) {
            last_poll_us = t_us;
            poll_sensor();
        }
        /* After a long block (FRC) this fires once: the average then covers
         * the whole gap, which is still correct (pms_rx kept receiving). */
        if (t_us - last_pm_us >= (int64_t)PM_REPORT_MS * 1000) {
            last_pm_us = t_us;
            report_pm();
        }
        /* After a long blocking call, restart the cadence instead of
         * running many catch-up iterations back to back. */
        if (xTaskGetTickCount() - last_wake > pdMS_TO_TICKS(LOOP_MS)) {
            last_wake = xTaskGetTickCount();
        }
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(LOOP_MS));
    }
}

