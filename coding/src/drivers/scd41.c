/*
 * scd41.c - Minimal SCD41 driver.
 *
 * Transfer rules (SCD4x DS v1.1 sec 3.2-3.3 p7):
 *  - every command is a 16-bit word, MSB first, no CRC;
 *  - every data word is followed by a CRC-8;
 *  - after a command, wait its execution time BEFORE the read header.
 *    That is why we use i2c_master_transmit (ends with STOP), a delay, then
 *    i2c_master_receive - never i2c_master_transmit_receive, which sends a
 *    repeated START with no gap and would be NACKed.
 *
 * FreeRTOS tick = 10 ms here, so pdMS_TO_TICKS(1) == 0: the 1 ms waits use
 * esp_rom_delay_us(); waits >= 400 ms use vTaskDelay() so other tasks run.
 */
#include "scd41.h"
#include "app_config.h"

#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "scd41";
static i2c_master_dev_handle_t s_dev;

void scd41_bind(i2c_master_dev_handle_t dev) { s_dev = dev; }

uint8_t scd41_crc8(const uint8_t *data, int len)
{
    uint8_t crc = 0xFF;
    for (int i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

/* Wait for the command execution time. */
static void exec_wait(uint32_t ms)
{
    if (ms < 20) {
        esp_rom_delay_us(ms * 1000);        /* short busy wait, below one tick */
    } else {
        vTaskDelay(pdMS_TO_TICKS(ms) + 1);  /* +1 tick: never shorter than asked */
    }
}

/* Send a command with optional data words (each gets a CRC). */
static esp_err_t send_cmd(uint16_t cmd, const uint16_t *words, int n_words)
{
    uint8_t buf[2 + 3 * 2];
    int len = 0;
    buf[len++] = cmd >> 8;
    buf[len++] = cmd & 0xFF;
    for (int i = 0; i < n_words; i++) {
        buf[len++] = words[i] >> 8;
        buf[len++] = words[i] & 0xFF;
        buf[len] = scd41_crc8(&buf[len - 2], 2);
        len++;
    }
    /* ESP_ERR_INVALID_RESPONSE = NACK or hardware timeout (i2c_master.c) */
    return i2c_master_transmit(s_dev, buf, len, APP_I2C_TIMEOUT_SCD41_MS);
}

/* Read n words, checking each CRC. */
static esp_err_t read_words(uint16_t *words, int n_words)
{
    uint8_t buf[3 * 3];
    esp_err_t err = i2c_master_receive(s_dev, buf, 3 * n_words, APP_I2C_TIMEOUT_SCD41_MS);
    if (err != ESP_OK) {
        return err;
    }
    for (int i = 0; i < n_words; i++) {
        if (scd41_crc8(&buf[3 * i], 2) != buf[3 * i + 2]) {
            ESP_LOGW(TAG, "CRC mismatch on word %d", i);
            return ESP_ERR_INVALID_CRC;
        }
        words[i] = (uint16_t)(buf[3 * i] << 8) | buf[3 * i + 1];
    }
    return ESP_OK;
}

/* Command -> wait -> read. */
static esp_err_t cmd_read(uint16_t cmd, uint32_t exec_ms, uint16_t *words, int n_words)
{
    esp_err_t err = send_cmd(cmd, NULL, 0);
    if (err != ESP_OK) {
        return err;
    }
    exec_wait(exec_ms);
    return read_words(words, n_words);
}

esp_err_t scd41_start_periodic(void)
{
    return send_cmd(0x21B1, NULL, 0);
}

esp_err_t scd41_start_low_power_periodic(void)
{
    return send_cmd(0x21AC, NULL, 0);
}

esp_err_t scd41_stop_periodic(void)
{
    /*
     * If the sensor is already idle it may NACK; the caller treats that as
     * non-fatal. Always wait the 500 ms execution time (Table 9 p8, sec 3.6 p10).
     */
    esp_err_t err = send_cmd(0x3F86, NULL, 0);
    exec_wait(500);
    return err;
}

esp_err_t scd41_get_data_ready(bool *ready)
{
    uint16_t w;
    esp_err_t err = cmd_read(0xE4B8, 1, &w, 1);
    if (err == ESP_OK) {
        /* Lowest 11 bits all 0 -> not ready (Table 22 p14; 0x8000 = not ready). */
        *ready = (w & 0x07FF) != 0;
    }
    return err;
}

esp_err_t scd41_read_measurement(scd41_meas_t *m)
{
    uint16_t w[3];
    esp_err_t err = cmd_read(0xEC05, 1, w, 3);
    if (err != ESP_OK) {
        return err;
    }
    /* Conversions: Table 11 p9 */
    m->co2_ppm = w[0];
    m->temp_c = -45.0f + 175.0f * (float)w[1] / 65536.0f;
    m->rh_pct = 100.0f * (float)w[2] / 65536.0f;
    return ESP_OK;
}

esp_err_t scd41_set_ambient_pressure(uint32_t pa)
{
    uint16_t w = (uint16_t)(pa / 100);  /* word = Pa / 100 (Table 17 p12) */
    esp_err_t err = send_cmd(0xE000, &w, 1);
    exec_wait(1);
    return err;
}

esp_err_t scd41_set_temp_offset(float offset_c)
{
    /* word = T_offset * 2^16 / 175 (Table 13 p10) */
    uint16_t w = (uint16_t)(offset_c * 65536.0f / 175.0f + 0.5f);
    esp_err_t err = send_cmd(0x241D, &w, 1);
    exec_wait(1);
    return err;
}

esp_err_t scd41_get_temp_offset(float *offset_c)
{
    uint16_t w;
    esp_err_t err = cmd_read(0x2318, 1, &w, 1);
    if (err == ESP_OK) {
        *offset_c = 175.0f * (float)w / 65536.0f;
    }
    return err;
}

esp_err_t scd41_set_altitude(uint16_t metres)
{
    esp_err_t err = send_cmd(0x2427, &metres, 1);
    exec_wait(1);
    return err;
}

esp_err_t scd41_set_asc(bool enable)
{
    uint16_t w = enable ? 1 : 0;
    esp_err_t err = send_cmd(0x2416, &w, 1);
    exec_wait(1);
    return err;
}

esp_err_t scd41_get_asc(bool *enabled)
{
    uint16_t w;
    esp_err_t err = cmd_read(0x2313, 1, &w, 1);
    if (err == ESP_OK) {
        *enabled = (w != 0);
    }
    return err;
}

esp_err_t scd41_get_serial(uint64_t *serial)
{
    uint16_t w[3];
    esp_err_t err = cmd_read(0x3682, 1, w, 3);
    if (err == ESP_OK) {
        *serial = ((uint64_t)w[0] << 32) | ((uint64_t)w[1] << 16) | w[2];
    }
    return err;
}

esp_err_t scd41_persist_settings(void)
{
    /* EEPROM: >= 2000 write cycles only (sec 3.9.1 p15). */
    esp_err_t err = send_cmd(0x3615, NULL, 0);
    exec_wait(800);
    return err;
}

esp_err_t scd41_reinit(void)
{
    /* Reload user settings from EEPROM into RAM and reset internal state
     * (Table 9 p8, sec 3.9.3 p15, exec time 20 ms). Idle-only; does not write EEPROM. */
    esp_err_t err = send_cmd(0x3646, NULL, 0);
    exec_wait(20);
    return err;
}

esp_err_t scd41_measure_single_shot(void)
{
    esp_err_t err = send_cmd(0x219D, NULL, 0);
    exec_wait(5000);
    return err;
}

esp_err_t scd41_forced_recalibration(uint16_t target_ppm, int16_t *correction_ppm)
{
    esp_err_t err = send_cmd(0x362F, &target_ppm, 1);
    if (err != ESP_OK) {
        return err;
    }
    exec_wait(400);
    uint16_t w;
    err = read_words(&w, 1);
    if (err != ESP_OK) {
        return err;
    }
    if (w == 0xFFFF) {
        return ESP_FAIL;   /* FRC failed (sec 3.7.1 p12) */
    }
    *correction_ppm = (int16_t)((int32_t)w - 0x8000);
    return ESP_OK;
}

