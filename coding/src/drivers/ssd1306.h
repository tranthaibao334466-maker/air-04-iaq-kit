/*
 * ssd1306.h - Thin SSD1306 128x64 I2C driver with a 1024-byte framebuffer.
 * Command codes: Solomon Systech SSD1306 datasheet rev 1.1, Table 9-1 p28-32.
 *
 * Lookalike: many "SSD1306" modules actually carry an SH1106 (132-column
 * RAM, no horizontal addressing, no 0x21/0x22). This driver uses page
 * addressing only, so it works on both; set OLED_COLUMN_OFFSET in
 * app_config.h (2 = SH1106, 0 = SSD1306). Wrong offset -> image shifted by
 * 2 px with a thin garbage strip on one edge.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#define SSD1306_WIDTH  128
#define SSD1306_HEIGHT 64

esp_err_t ssd1306_init(i2c_master_dev_handle_t dev);
esp_err_t ssd1306_flush(void);                 /* send framebuffer to the panel */
esp_err_t ssd1306_set_contrast(uint8_t value); /* 0x81 */
esp_err_t ssd1306_display_on(bool on);         /* 0xAF / 0xAE */

void ssd1306_clear(void);
void ssd1306_pixel(int x, int y, bool on);
void ssd1306_hline(int x0, int x1, int y);
void ssd1306_vline(int x, int y0, int y1);

/* Text with the 5x7 font. scale 1 -> 6x8 cell, 2 -> 12x16 cell. Returns end x. */
int ssd1306_text(int x, int y, const char *s, int scale);
