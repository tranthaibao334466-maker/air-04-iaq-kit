/*
 * sensor_mgr.c - Sensor lifecycle, polling, I2C recovery, FRC and soft reset.
 */
#include "sensor_mgr.h"
#include "app_config.h"

#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "i2c_bus.h"
#include "scd41.h"
#include "pms7003.h"
#include "ssd1306.h"
#include "ui.h"
#include "lab_mgr.h"

static const char *TAG = "sensor";

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_oled_dev;
static i2c_master_dev_handle_t s_scd_dev;

static int s_err_count;
static bool s_scd_running;        /* true once SCD41 measurement mode is active */
/* FRC countdown on screen: new readings must not draw over it. */
static bool s_countdown_shown;
static int64_t s_mode_start_us;   /* when the current measurement mode started */
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
static int s_single_shot_skip;    /* discard first 2 single shots (sec 3.10 p17) */
#else
static int64_t s_last_scd_retry_us;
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

/* now_s: used by CSV log and single-shot mode only. */
__attribute__((unused)) static int64_t now_s(void) { return esp_timer_get_time() / 1000000; }

const char *sensor_mgr_mode_name(void)
{
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
    return "single";
#else
    return s_low_power ? "lp" : "fast";
#endif
}

int sensor_mgr_mode_period_s(void)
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

void sensor_mgr_set_countdown_shown(bool shown)
{
    s_countdown_shown = shown;
}

void sensor_mgr_redraw(void)
{
    if (!s_countdown_shown) {
        note_result(ui_render());
    }
}

/* ------------------------------------------------------------------ */
/* Boot initialization                                                 */
/* ------------------------------------------------------------------ */
void sensor_mgr_init(void)
{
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
        sensor_mgr_redraw();
    }
}

/* ------------------------------------------------------------------ */
/* Measurement polling and dispatch                                    */
/* ------------------------------------------------------------------ */
static void handle_measurement(const scd41_meas_t *m)
{
#if APP_CSV_LOG
    printf("%lld,%u,%.2f,%.2f\n", now_s(), m->co2_ppm, m->temp_c, m->rh_pct);
#endif
#if APP_WEBSERIAL_PROTO
    ws_send_data(lab_mgr_now_ms(), lab_mgr_elapsed_ms(), m);
#endif
    ui_set_co2(m);
    sensor_mgr_redraw();
}

void sensor_mgr_report_pm(void)
{
    pms7003_avg_t a;
    pms7003_take(&a);
#if APP_WEBSERIAL_PROTO
    ws_send_pm(lab_mgr_now_ms(), lab_mgr_elapsed_ms(), &a);
#endif
    ui_set_pm(&a);
    sensor_mgr_redraw();
}

void sensor_mgr_poll_co2(void)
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
bool sensor_mgr_run_frc(uint16_t target_ppm, char *why, size_t why_len)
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
        sensor_mgr_redraw();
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
    sensor_mgr_redraw();
    return ok;
}

/* ------------------------------------------------------------------ */
/* Web Serial helpers: soft reset, mode switch, status snapshot         */
/* ------------------------------------------------------------------ */
#if APP_WEBSERIAL_PROTO
esp_err_t sensor_mgr_soft_reset(void)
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

#if SCD41_MODE != SCD41_MODE_SINGLE_SHOT
esp_err_t sensor_mgr_set_low_power(bool want_lp)
{
    if (want_lp == s_low_power) {
        return ESP_OK;
    }
    scd41_stop_periodic();          /* + 500 ms wait inside */
    s_low_power = want_lp;
    esp_err_t err = sensor_start_mode();
    note_result(err);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "mode -> %s", sensor_mgr_mode_name());
    }
    return err;
}
#endif

void sensor_mgr_fill_status(ws_status_t *st)
{
    st->serial = s_serial;
    st->mode = sensor_mgr_mode_name();
    st->period_s = sensor_mgr_mode_period_s();
    st->offset_c = s_offset_c;
    st->asc = s_asc;
    st->altitude_m = SCD41_ALTITUDE_M;
    st->run_s = (esp_timer_get_time() - s_mode_start_us) / 1000000;
    pms7003_get_stats(&st->pm);
}
#endif
