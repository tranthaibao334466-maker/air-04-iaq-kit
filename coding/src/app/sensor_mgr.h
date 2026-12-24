/*
 * sensor_mgr.h - Sensor lifecycle, polling, I2C recovery, FRC and soft reset.
 *
 * All I2C traffic (SCD41 + OLED) stays in the main task through this module.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "webserial.h"

/* Initialize PMS7003, shared I2C bus, OLED and SCD41 (call once at boot). */
void sensor_mgr_init(void);

/* Redraw the OLED unless an FRC button countdown overlay is active. */
void sensor_mgr_redraw(void);

/* Toggle suppression of normal OLED redraws while the button countdown is shown. */
void sensor_mgr_set_countdown_shown(bool shown);

/* Poll SCD41 according to SCD41_MODE and dispatch readings to UI / Web / CSV. */
void sensor_mgr_poll_co2(void);

/* Take the 5 s PMS7003 mean and dispatch to UI / Web Serial. */
void sensor_mgr_report_pm(void);

/*
 * Run SCD41 Forced Recalibration (FRC). Blocks ~4-6 s (OLED + FRC).
 * Returns true on success and writes a short ASCII summary into why.
 */
bool sensor_mgr_run_frc(uint16_t target_ppm, char *why, size_t why_len);

/* Current SCD41 mode string ("fast" | "lp" | "single") and period in seconds. */
const char *sensor_mgr_mode_name(void);
int sensor_mgr_mode_period_s(void);

#if APP_WEBSERIAL_PROTO
/*
 * Soft-reset both sensors without rebooting the ESP32 (keeps USB Web Serial alive).
 * Blocks ~2.5 s total (PMS sleep + SCD41 stop/reinit/start).
 */
esp_err_t sensor_mgr_soft_reset(void);

#if SCD41_MODE != SCD41_MODE_SINGLE_SHOT
/* Switch between periodic (5 s) and low-power periodic (~30 s) measurement. */
esp_err_t sensor_mgr_set_low_power(bool want_lp);
#endif

/* Populate the sensor-owned fields of a ws_status_t reply. */
void sensor_mgr_fill_status(ws_status_t *st);
#endif
