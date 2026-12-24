/*
 * i2c_bus.h - One shared I2C master bus (ESP-IDF 6.x i2c_master driver).
 * The bus is created once here and its handle is injected into each
 * device driver (scd41, ssd1306).
 */
#pragma once

#include "esp_err.h"
#include "driver/i2c_master.h"

/* Create the bus, run one bus-clear (OLED has no RES# pin), return handle. */
esp_err_t i2c_bus_init(i2c_master_bus_handle_t *out_bus);

/* Add a 7-bit device at APP_I2C_FREQ_HZ. */
esp_err_t i2c_bus_add(i2c_master_bus_handle_t bus, uint16_t addr,
                      i2c_master_dev_handle_t *out_dev);

/* Probe 0x08..0x77 and log every address that ACKs (bring-up check). */
void i2c_bus_scan(i2c_master_bus_handle_t bus);

/*
 * Bus clear: up to 9 SCL pulses while SDA is held low, then STOP
 * (UM10204 sec 3.1.16 p19; ESP-IDF i2c_master_bus_reset).
 * Devices must be re-initialised afterwards.
 */
esp_err_t i2c_bus_recover(i2c_master_bus_handle_t bus);
