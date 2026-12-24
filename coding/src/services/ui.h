/*
 * ui.h - Screen layouts on the 128x64 OLED (draw into framebuffer + flush).
 *
 * Three pages, short press on BOOT = next page:
 *   UI_PAGE_CO2  CO2 large + T/RH + CO2 trend (as before)
 *   UI_PAGE_PM   PM2.5 large + PM1/PM10 + PM2.5 trend
 *   UI_PAGE_SUM  summary: CO2, PM2.5, PM10, T, RH as text
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "scd41.h"
#include "pms7003.h"

typedef enum {
    UI_PAGE_CO2,
    UI_PAGE_PM,
    UI_PAGE_SUM,
    UI_PAGE_COUNT,
} ui_page_t;

/* Store a new reading (and add it to its trend chart). Does not draw. */
void ui_set_co2(const scd41_meas_t *m);
void ui_set_pm(const pms7003_avg_t *a);

void ui_next_page(void);

/* Draw the current page from the stored readings. */
esp_err_t ui_render(void);

esp_err_t ui_show_message(const char *line1, const char *line2, const char *line3);
esp_err_t ui_show_countdown(int seconds_left);  /* FRC hold countdown */
/* Short tag (<= 4 chars, e.g. "L1") drawn on the pages; NULL or "" hides it. */
void ui_set_tag(const char *tag);
