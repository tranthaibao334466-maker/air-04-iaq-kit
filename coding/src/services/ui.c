/*
 * ui.c - OLED pages (128 x 64). Short press on BOOT = next page.
 *
 * Page 1, CO2:
 *   y 0..13   "1234" (2x font)  "ppm"  "CO2" + level label (GOOD / MID / HIGH)
 *   y 17..24  "25.3C  45.2%RH"   lab tag at x 104 (e.g. "L1")
 *   y 27..63  CO2 trend chart, 128 columns, autoscaled, min/max labels
 * Page 2, PM (PMS7003, atmospheric values, mean of each 5 s window):
 *   y 0..13   PM2.5 (2x font) "ug/m3"  "PM2.5"
 *   y 17..24  "PM1 8  PM10 15"     lab tag at x 104
 *   y 27..63  PM2.5 trend chart (one point per 5 s)
 * Page 3, summary: CO2, PM2.5, PM10, T, RH as text lines.
 *
 * ASCII only (5x7 font has no Vietnamese diacritics), <= 21 chars per line.
 * No PM labels such as GOOD/BAD: no health judgement on this device.
 */
#include "ui.h"
#include "app_config.h"
#include "ssd1306.h"

#include <stdio.h>
#include <stdbool.h>

#define CHART_Y0   27
#define CHART_Y1   63
#define CHART_W    SSD1306_WIDTH

/* One trend chart: ring buffer of CHART_W points. */
typedef struct {
    uint16_t points[CHART_W];
    int count;       /* points stored (<= CHART_W) */
    int head;        /* next write index */
    uint32_t acc;    /* decimation accumulator */
    int acc_n;
    int per_point;   /* readings averaged per column */
    int min_span;    /* autoscale never zooms tighter than this */
} chart_t;

static chart_t s_co2_chart = { .per_point = CHART_SAMPLES_PER_POINT, .min_span = CHART_MIN_SPAN_PPM };
static chart_t s_pm_chart = { .per_point = 1, .min_span = PM_CHART_MIN_SPAN };

static scd41_meas_t s_co2;
static bool s_have_co2;
static pms7003_avg_t s_pm;     /* last 5 s window */
static bool s_have_pm;         /* s_pm holds a valid window */
static pms7003_state_t s_pm_st = PMS7003_ST_OFF;

static ui_page_t s_page = UI_PAGE_CO2;
static char s_tag[5];          /* lab tag, <= 4 chars, "" = hidden */

void ui_set_tag(const char *tag)
{
    snprintf(s_tag, sizeof(s_tag), "%s", tag ? tag : "");
}

void ui_next_page(void)
{
    s_page = (ui_page_t)((s_page + 1) % UI_PAGE_COUNT);
}

static void chart_push(chart_t *c, uint16_t v)
{
    c->acc += v;
    if (++c->acc_n < c->per_point) {
        return;
    }
    c->points[c->head] = (uint16_t)(c->acc / c->acc_n);
    c->acc = 0;
    c->acc_n = 0;
    c->head = (c->head + 1) % CHART_W;
    if (c->count < CHART_W) {
        c->count++;
    }
}

void ui_set_co2(const scd41_meas_t *m)
{
    s_co2 = *m;
    s_have_co2 = true;
    chart_push(&s_co2_chart, m->co2_ppm);
}

void ui_set_pm(const pms7003_avg_t *a)
{
    s_pm_st = a->st;
    /* Only a window with frames after the warm-up is shown and charted. */
    s_have_pm = (a->st == PMS7003_ST_OK && a->n > 0);
    if (s_have_pm) {
        s_pm = *a;
        chart_push(&s_pm_chart, a->pm25);
    }
}

static const char *co2_level(uint16_t ppm)
{
    /* [Gia dinh] teaching thresholds, not a medical/health judgement */
    if (ppm <= CO2_LEVEL_GOOD_MAX) return "GOOD";
    if (ppm <= CO2_LEVEL_MID_MAX) return "MID";
    return "HIGH";
}

/* Short reason when no PM value can be shown (<= 17 chars: lab tag at x 104). */
static const char *pm_reason(void)
{
    switch (s_pm_st) {
    case PMS7003_ST_WARMUP: return "PM: khoi dong 30s";
    case PMS7003_ST_NODATA: return "PM: mat du lieu";
    case PMS7003_ST_OFF:    return "PM: chua bat";
    default:                return "PM: dang do...";
    }
}

static void draw_chart(const chart_t *c, const char *empty_text)
{
    if (c->count < 2) {
        ssd1306_text(4, 42, empty_text, 1);
        return;
    }
    /* Autoscale with a minimum span so sensor noise is not magnified. */
    uint16_t lo = 0xFFFF, hi = 0;
    for (int i = 0; i < c->count; i++) {
        uint16_t v = c->points[(c->head - c->count + i + CHART_W) % CHART_W];
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    if (hi - lo < c->min_span) {
        int mid = (hi + lo) / 2;
        lo = (mid > c->min_span / 2) ? mid - c->min_span / 2 : 0;
        hi = lo + c->min_span;
    }
    const int h = CHART_Y1 - CHART_Y0;
    int prev_y = -1;
    /* Newest point at the right edge. */
    int x = CHART_W - c->count;
    for (int i = 0; i < c->count; i++, x++) {
        uint16_t v = c->points[(c->head - c->count + i + CHART_W) % CHART_W];
        int y = CHART_Y1 - (int)((uint32_t)(v - lo) * h / (hi - lo));
        if (prev_y >= 0) {
            ssd1306_vline(x, prev_y, y);    /* join points */
        } else {
            ssd1306_pixel(x, y, true);
        }
        prev_y = y;
    }
    char buf[8];
    snprintf(buf, sizeof(buf), "%u", hi);
    ssd1306_text(0, CHART_Y0, buf, 1);
    snprintf(buf, sizeof(buf), "%u", lo);
    ssd1306_text(0, CHART_Y1 - 7, buf, 1);
}

static void draw_tag(int y)
{
    if (s_tag[0]) {
        ssd1306_text(104, y, s_tag, 1);
    }
}

static void page_co2(void)
{
    char buf[24];
    if (s_have_co2) {
        snprintf(buf, sizeof(buf), "%4u", s_co2.co2_ppm);
    } else {
        snprintf(buf, sizeof(buf), "----");
    }
    int x = ssd1306_text(0, 0, buf, 2);
    ssd1306_text(x + 2, 7, "ppm", 1);
    ssd1306_text(104, 0, "CO2", 1);
    if (s_have_co2) {
        ssd1306_text(104, 8, co2_level(s_co2.co2_ppm), 1);
        snprintf(buf, sizeof(buf), "%.1fC  %.1f%%RH", s_co2.temp_c, s_co2.rh_pct);
    } else {
        snprintf(buf, sizeof(buf), "SCD41 dang do...");
    }
    ssd1306_text(0, 17, buf, 1);
    draw_tag(17);
    ssd1306_hline(0, SSD1306_WIDTH - 1, 25);
    draw_chart(&s_co2_chart, "dang thu du lieu");
}

static void page_pm(void)
{
    char buf[24];
    if (s_have_pm) {
        snprintf(buf, sizeof(buf), "%4u", s_pm.pm25);
    } else {
        snprintf(buf, sizeof(buf), "  --");
    }
    int x = ssd1306_text(0, 0, buf, 2);
    ssd1306_text(x + 2, 7, "ug/m3", 1);
    ssd1306_text(98, 0, "PM2.5", 1);
    if (s_have_pm) {
        snprintf(buf, sizeof(buf), "PM1 %u PM10 %u", s_pm.pm1, s_pm.pm10);
        ssd1306_text(0, 17, buf, 1);
    } else {
        ssd1306_text(0, 17, pm_reason(), 1);
    }
    draw_tag(17);
    ssd1306_hline(0, SSD1306_WIDTH - 1, 25);
    draw_chart(&s_pm_chart, "chua co du lieu PM");
}

static void page_summary(void)
{
    char buf[24];
    ssd1306_text(0, 0, "TONG HOP", 1);
    draw_tag(0);
    ssd1306_hline(0, SSD1306_WIDTH - 1, 9);
    if (s_have_co2) {
        snprintf(buf, sizeof(buf), "CO2   %5u ppm", s_co2.co2_ppm);
    } else {
        snprintf(buf, sizeof(buf), "CO2    ---- ppm");
    }
    ssd1306_text(0, 13, buf, 1);
    if (s_have_pm) {
        snprintf(buf, sizeof(buf), "PM2.5 %5u ug/m3", s_pm.pm25);
        ssd1306_text(0, 23, buf, 1);
        snprintf(buf, sizeof(buf), "PM10  %5u ug/m3", s_pm.pm10);
        ssd1306_text(0, 33, buf, 1);
    } else {
        ssd1306_text(0, 23, "PM2.5    -- ug/m3", 1);
        ssd1306_text(0, 33, pm_reason(), 1);
    }
    if (s_have_co2) {
        snprintf(buf, sizeof(buf), "T     %5.1f C", s_co2.temp_c);
        ssd1306_text(0, 43, buf, 1);
        snprintf(buf, sizeof(buf), "RH    %5.1f %%", s_co2.rh_pct);
        ssd1306_text(0, 53, buf, 1);
    } else {
        ssd1306_text(0, 43, "T      --.- C", 1);
        ssd1306_text(0, 53, "RH     --.- %", 1);
    }
}

esp_err_t ui_render(void)
{
    ssd1306_clear();
    switch (s_page) {
    case UI_PAGE_PM:  page_pm(); break;
    case UI_PAGE_SUM: page_summary(); break;
    default:          page_co2(); break;
    }
    return ssd1306_flush();
}

esp_err_t ui_show_message(const char *line1, const char *line2, const char *line3)
{
    ssd1306_clear();
    if (line1) ssd1306_text(0, 4, line1, 2);
    if (line2) ssd1306_text(0, 30, line2, 1);
    if (line3) ssd1306_text(0, 44, line3, 1);
    return ssd1306_flush();
}

esp_err_t ui_show_countdown(int seconds_left)
{
    char buf[24];
    snprintf(buf, sizeof(buf), "hold BOOT: %d s", seconds_left);
    return ui_show_message("FRC", buf, "tha nut = cancel");
}
