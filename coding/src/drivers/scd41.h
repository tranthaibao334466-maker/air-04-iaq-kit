/*
 * scd41.h - Minimal Sensirion SCD41 driver (I2C, ESP-IDF i2c_master).
 * Source of every command code / timing: SCD4x datasheet v1.1 (Apr 2021),
 * Table 9 p8, in references/datasheet/SCD41.PDF.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

typedef struct {
    uint16_t co2_ppm;
    float temp_c;
    float rh_pct;
} scd41_meas_t;

/* Bind the driver to a device handle already added to the bus. */
void scd41_bind(i2c_master_dev_handle_t dev);

/* CRC-8 (poly 0x31, init 0xFF). Test vector 0xBEEF -> 0x92 (Table 30 p18). */
uint8_t scd41_crc8(const uint8_t *data, int len);

/* Periodic-mode commands (allowed while measuring, sec 3.5 p9) */
esp_err_t scd41_start_periodic(void);           /* 0x21B1 */
esp_err_t scd41_start_low_power_periodic(void); /* 0x21AC */
esp_err_t scd41_stop_periodic(void);            /* 0x3F86, waits 500 ms */
esp_err_t scd41_get_data_ready(bool *ready);    /* 0xE4B8 */
esp_err_t scd41_read_measurement(scd41_meas_t *m); /* 0xEC05 */
esp_err_t scd41_set_ambient_pressure(uint32_t pa); /* 0xE000 */

/* Idle-only commands (call after scd41_stop_periodic) */
esp_err_t scd41_set_temp_offset(float offset_c);   /* 0x241D */
esp_err_t scd41_get_temp_offset(float *offset_c);  /* 0x2318 */
esp_err_t scd41_set_altitude(uint16_t metres);     /* 0x2427 */
esp_err_t scd41_set_asc(bool enable);              /* 0x2416 */
esp_err_t scd41_get_asc(bool *enabled);            /* 0x2313 */
esp_err_t scd41_get_serial(uint64_t *serial);      /* 0x3682 */
esp_err_t scd41_persist_settings(void);            /* 0x3615, EEPROM! */
esp_err_t scd41_reinit(void);                      /* 0x3646, waits 20 ms, no EEPROM write */
esp_err_t scd41_measure_single_shot(void);         /* 0x219D, waits 5 s */

/*
 * Forced recalibration (0x362F). Sensor must be idle (stop first).
 * correction_ppm = returned word - 0x8000. Returns ESP_FAIL on 0xFFFF.
 */
esp_err_t scd41_forced_recalibration(uint16_t target_ppm, int16_t *correction_ppm);
