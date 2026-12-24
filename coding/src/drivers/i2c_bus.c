/*
 * i2c_bus.c - Shared I2C bus setup and recovery.
 */
#include "i2c_bus.h"
#include "app_config.h"
#include "esp_log.h"

static const char *TAG = "i2c_bus";

esp_err_t i2c_bus_init(i2c_master_bus_handle_t *out_bus)
{
    i2c_master_bus_config_t cfg = {
        .i2c_port = APP_I2C_PORT,
        .sda_io_num = APP_I2C_SDA_GPIO,
        .scl_io_num = APP_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,      /* APB 80 MHz */
        .glitch_ignore_cnt = APP_I2C_GLITCH_CNT,
        .intr_priority = 0,
        .trans_queue_depth = 0,                 /* synchronous transfers only */
        .flags.enable_internal_pullup = APP_I2C_INTERNAL_PULLUP,
    };
    esp_err_t err = i2c_new_master_bus(&cfg, out_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_new_master_bus failed: %s", esp_err_to_name(err));
        return err;
    }
    /*
     * A reset of only the ESP32 (EN button, serial monitor auto-reset) can
     * leave the SCD41 or OLED in the middle of a byte, holding SDA low.
     * One bus clear at boot releases it.
     */
    err = i2c_master_bus_reset(*out_bus);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "boot bus clear: %s (check pull-ups / wiring)", esp_err_to_name(err));
    }
    return ESP_OK;
}

esp_err_t i2c_bus_add(i2c_master_bus_handle_t bus, uint16_t addr,
                      i2c_master_dev_handle_t *out_dev)
{
    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = APP_I2C_FREQ_HZ,
        .scl_wait_us = 0,   /* 0 = driver default clock-stretch timeout */
    };
    return i2c_master_bus_add_device(bus, &dev, out_dev);
}

void i2c_bus_scan(i2c_master_bus_handle_t bus)
{
    int found = 0;
    for (uint16_t a = 0x08; a < 0x78; a++) {
        if (i2c_master_probe(bus, a, 20) == ESP_OK) {
            ESP_LOGI(TAG, "found device at 0x%02X", a);
            found++;
        }
    }
    /* Expected: 0x3C (OLED) and 0x62 (SCD41). None found -> pull-ups/wiring. */
    ESP_LOGI(TAG, "scan done, %d device(s)", found);
}

esp_err_t i2c_bus_recover(i2c_master_bus_handle_t bus)
{
    ESP_LOGW(TAG, "recovering bus (bus clear)");
    return i2c_master_bus_reset(bus);
}

