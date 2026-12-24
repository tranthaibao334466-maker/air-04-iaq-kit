/*
 * ssd1306.c - Thin SSD1306 driver.
 *
 * I2C frame (SSD1306 DS sec 8.1.5.2 p20, Fig 8-7):
 *   [addr+W] [control byte] [bytes...]
 *   control 0x00 = command stream, 0x40 = data (GDDRAM) stream.
 * The SSD1306 is write-only over I2C (no status read, sec 10.1.21 p43).
 *
 * Bus cost per full frame at 100 kHz:
 *   1025 data bytes + ~8 command bytes ~ 9.3 kbit ~ 95 ms.
 */
#include "ssd1306.h"
#include "app_config.h"
#include "font5x7.h"

#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ssd1306";
static i2c_master_dev_handle_t s_dev;

/* Framebuffer: 8 pages x 128 columns, bit 0 = top row of the page (p25). */
static uint8_t s_fb[SSD1306_WIDTH * SSD1306_HEIGHT / 8];

static esp_err_t send_cmds(const uint8_t *cmds, size_t n)
{
    uint8_t buf[1 + 32];
    if (n > 32) {
        return ESP_ERR_INVALID_SIZE;
    }
    buf[0] = 0x00;                      /* control byte: commands follow */
    memcpy(&buf[1], cmds, n);
    return i2c_master_transmit(s_dev, buf, n + 1, APP_I2C_TIMEOUT_OLED_MS);
}

esp_err_t ssd1306_init(i2c_master_dev_handle_t dev)
{
    s_dev = dev;
    const uint8_t init[] = {
        0xAE,                   /* display off (p37) */
        0xD5, OLED_CLOCK_DIV,   /* clock divide / oscillator (p40) */
        0xA8, 0x3F,             /* multiplex 64 (p31) */
        0xD3, 0x00,             /* display offset 0 (p37) */
        0x40,                   /* start line 0 (p31) */
        0x8D, OLED_CHARGE_PUMP, /* charge pump [UNCITED: later DS rev / app note] */
        /*
         * Page addressing mode (0x20 0x02, p30). We do NOT use horizontal mode
         * or the 0x21/0x22 window commands: SH1106 clones (often sold as
         * "SSD1306") do not have them, and the image came out garbled.
         * Page mode (0xB0|page + column low/high) works on both chips.
         */
        0x20, 0x02,
        0xA1,                   /* segment remap: col 127 -> SEG0 (p31) */
        0xC8,                   /* COM scan remapped (p31) */
        0xDA, 0x12,             /* COM pins alternative config for 128x64 (p40) */
        0x81, OLED_CONTRAST,    /* contrast (p36) */
        0xD9, OLED_PRECHARGE,   /* pre-charge (p40) */
        0xDB, OLED_VCOMH,       /* VCOMH deselect level (p43) */
        0xA4,                   /* output follows RAM (p37) */
        0xA6,                   /* normal (not inverted) (p37) */
    };
    esp_err_t err = send_cmds(init, sizeof(init));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "init failed: %s (address 0x%02X? pull-ups?)",
                 esp_err_to_name(err), OLED_I2C_ADDR);
        return err;
    }
    ssd1306_clear();
    err = ssd1306_flush();              /* clear RAM before turning on */
    if (err != ESP_OK) {
        return err;
    }
    err = ssd1306_display_on(true);
    vTaskDelay(pdMS_TO_TICKS(100));     /* SEG/COM on after t_AF = 100 ms (sec 8.9 p27) */
    return err;
}

esp_err_t ssd1306_display_on(bool on)
{
    uint8_t c = on ? 0xAF : 0xAE;
    return send_cmds(&c, 1);
}

esp_err_t ssd1306_set_contrast(uint8_t value)
{
    uint8_t c[2] = {0x81, value};
    return send_cmds(c, 2);
}

esp_err_t ssd1306_flush(void)
{
    /*
     * Page-mode flush, one page (8 pixel rows) at a time:
     *   cmd  : 0xB0|page, column low nibble, column high nibble (p30-31, p34)
     *   data : 0x40 + 128 bytes, sent in 32-byte chunks
     * OLED_COLUMN_OFFSET = 2 on SH1106 (132-column RAM, visible cols 2..129),
     * 0 on a genuine SSD1306. The column pointer does not auto-advance to the
     * next page in page mode, so every page is addressed explicitly.
     * Bus cost: 8 x (4 + 4 x 33) bytes ~ 1.1 kB ~ 100 ms at 100 kHz.
     */
    uint8_t buf[1 + 32];
    for (int p = 0; p < SSD1306_HEIGHT / 8; p++) {
        const uint8_t addr[3] = {
            (uint8_t)(0xB0 | p),
            (uint8_t)(0x00 | (OLED_COLUMN_OFFSET & 0x0F)),
            (uint8_t)(0x10 | ((OLED_COLUMN_OFFSET >> 4) & 0x0F)),
        };
        esp_err_t err = send_cmds(addr, sizeof(addr));
        if (err != ESP_OK) {
            return err;
        }
        for (int i = 0; i < SSD1306_WIDTH; i += 32) {
            buf[0] = 0x40;                  /* control byte: data follows */
            memcpy(&buf[1], &s_fb[p * SSD1306_WIDTH + i], 32);
            err = i2c_master_transmit(s_dev, buf, sizeof(buf), APP_I2C_TIMEOUT_OLED_MS);
            if (err != ESP_OK) {
                return err;
            }
        }
    }
    return ESP_OK;
}

void ssd1306_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
}

void ssd1306_pixel(int x, int y, bool on)
{
    if (x < 0 || x >= SSD1306_WIDTH || y < 0 || y >= SSD1306_HEIGHT) {
        return;
    }
    uint8_t *p = &s_fb[(y / 8) * SSD1306_WIDTH + x];
    if (on) {
        *p |= (uint8_t)(1 << (y & 7));
    } else {
        *p &= (uint8_t)~(1 << (y & 7));
    }
}

void ssd1306_hline(int x0, int x1, int y)
{
    for (int x = x0; x <= x1; x++) {
        ssd1306_pixel(x, y, true);
    }
}

void ssd1306_vline(int x, int y0, int y1)
{
    if (y0 > y1) {
        int t = y0; y0 = y1; y1 = t;
    }
    for (int y = y0; y <= y1; y++) {
        ssd1306_pixel(x, y, true);
    }
}

static void draw_char(int x, int y, char c, int scale)
{
    if (c < 0x20 || c > 0x7E) {
        c = '?';
    }
    const uint8_t *g = font5x7[c - 0x20];
    for (int col = 0; col < 5; col++) {
        for (int row = 0; row < 7; row++) {
            if (g[col] & (1 << row)) {
                for (int dx = 0; dx < scale; dx++) {
                    for (int dy = 0; dy < scale; dy++) {
                        ssd1306_pixel(x + col * scale + dx, y + row * scale + dy, true);
                    }
                }
            }
        }
    }
}

int ssd1306_text(int x, int y, const char *s, int scale)
{
    while (*s) {
        draw_char(x, y, *s++, scale);
        x += 6 * scale;
    }
    return x;
}

