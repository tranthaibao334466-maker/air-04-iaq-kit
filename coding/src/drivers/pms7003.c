/*
 * pms7003.c - PMS7003 UART driver: frame parser task + 5 s averaging.
 *
 * Frame (PMS7003 DS V2.5 Appendix I), 32 bytes, 16-bit values high byte first:
 *   [0] 0x42  [1] 0x4D  [2..3] frame length = 2*13+2 = 28
 *   [4..9]   Data1-3  PM1.0 / PM2.5 / PM10, CF=1 ("factory environment")
 *   [10..15] Data4-6  PM1.0 / PM2.5 / PM10, atmospheric environment  <- used
 *            (Data6 = PM10 is inferred from the order [Suy luan])
 *   [16..27] Data7-12 particle counts >0.3 >0.5 >1.0 >2.5 >5.0 >10 um /0.1 L
 *   [28..29] Data13 reserved
 *   [30..31] check code = sum of bytes 0..29. The DS does not state its
 *            width; 16-bit compare is the common reading [Suy luan]. The first
 *            valid frame is logged raw so it can be checked at bring-up.
 */
#include "pms7003.h"
#include "app_config.h"

#include <string.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "pms";

#define FRAME_LEN        32
#define FRAME_DATA_LEN   28     /* value of bytes [2..3] */
#define EVENT_QUEUE_LEN  10
#define TASK_STACK       3072
#define TASK_PRIO        5      /* same as ws_rx (webserial.c), above app_main (1) */

static pms7003_config_t s_cfg;
static QueueHandle_t s_events;
static bool s_running;
/* Shared between the pms_rx task and the main loop: guarded by s_lock. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_init_us;
static int64_t s_last_valid_us;
static bool s_reset_parser;
static uint32_t s_sum_pm[3];
static uint32_t s_sum_cnt[PMS7003_N_COUNTS];
static uint16_t s_n;
static pms7003_stats_t s_stats;

/* Parser state: only the pms_rx task touches these. */
static uint8_t s_frame[FRAME_LEN];
static int s_idx;
static bool s_raw_logged;

/* Bench diagnostic (PMS_DEBUG_LOG): only the pms_rx task touches these. */
static uint32_t s_bytes;
static uint8_t s_last[8];

static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

const char *pms7003_state_name(pms7003_state_t st)
{
    switch (st) {
    case PMS7003_ST_WARMUP: return "warmup";
    case PMS7003_ST_OK:     return "ok";
    case PMS7003_ST_NODATA: return "nodata";
    default:                return "off";
    }
}

/* State from the timers. Call with s_lock held (reads s_last_valid_us). */
static pms7003_state_t state_now_locked(int64_t now_us)
{
    if (!s_running) {
        return PMS7003_ST_OFF;
    }
    if (now_us - s_init_us < (int64_t)s_cfg.warmup_s * 1000000) {
        return PMS7003_ST_WARMUP;
    }
    /* s_last_valid_us starts at init time, so a sensor that never sent a
     * frame is reported as NODATA as soon as the warm-up ends. */
    if (now_us - s_last_valid_us > (int64_t)s_cfg.nodata_s * 1000000) {
        return PMS7003_ST_NODATA;
    }
    return PMS7003_ST_OK;
}

/* ------------------------------------------------------------------ */
/* Frame check and accumulation                                         */
/* ------------------------------------------------------------------ */
static void log_raw(const uint8_t *f)
{
    char hex[FRAME_LEN * 3 + 1];
    for (int i = 0; i < FRAME_LEN; i++) {
        static const char d[] = "0123456789ABCDEF";
        hex[i * 3] = d[f[i] >> 4];
        hex[i * 3 + 1] = d[f[i] & 0x0F];
        hex[i * 3 + 2] = ' ';
    }
    hex[FRAME_LEN * 3 - 1] = '\0';
    ESP_LOGI(TAG, "first valid frame: %s", hex);
}

/* Returns true if the frame in s_frame is valid (and accumulates it). */
static bool process_frame(void)
{
    const uint8_t *f = s_frame;
    if (be16(&f[2]) != FRAME_DATA_LEN) {
        portENTER_CRITICAL(&s_lock);
        s_stats.len_err++;
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    uint16_t sum = 0;
    for (int i = 0; i < FRAME_LEN - 2; i++) {
        sum += f[i];
    }
    if (sum != be16(&f[30])) {
        portENTER_CRITICAL(&s_lock);
        s_stats.checksum_err++;
        portEXIT_CRITICAL(&s_lock);
        return false;
    }

    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    bool warm = now - s_init_us < (int64_t)s_cfg.warmup_s * 1000000;
    s_stats.frames_ok++;
    s_last_valid_us = now;
    if (!warm && s_n < UINT16_MAX) {
        for (int i = 0; i < 3; i++) {
            s_sum_pm[i] += be16(&f[10 + 2 * i]);           /* Data4-6 */
        }
        for (int i = 0; i < PMS7003_N_COUNTS; i++) {
            s_sum_cnt[i] += be16(&f[16 + 2 * i]);          /* Data7-12 */
        }
        s_n++;
    }
    portEXIT_CRITICAL(&s_lock);

    if (!s_raw_logged) {          /* outside the critical section */
        s_raw_logged = true;
        log_raw(f);
    }
    return true;
}

/*
 * After a bad frame, look for the next 0x42 0x4D inside the bytes already
 * received, so a real frame that started mid-way is not thrown away.
 */
static void resync(void)
{
    for (int k = 1; k < FRAME_LEN; k++) {
        if (s_frame[k] == 0x42 && (k == FRAME_LEN - 1 || s_frame[k + 1] == 0x4D)) {
            memmove(s_frame, &s_frame[k], FRAME_LEN - k);
            s_idx = FRAME_LEN - k;
            return;
        }
    }
    s_idx = 0;
}

static void feed(uint8_t b)
{
    s_last[s_bytes % sizeof(s_last)] = b;
    s_bytes++;
    if (s_idx == 0) {
        if (b == 0x42) {
            s_frame[s_idx++] = b;
        }
        return;
    }
    if (s_idx == 1) {
        if (b == 0x4D) {
            s_frame[s_idx++] = b;
        } else {
            s_idx = (b == 0x42) ? 1 : 0;   /* 0x42 0x42 0x4D: keep the 2nd 0x42 */
        }
        return;
    }
    s_frame[s_idx++] = b;
    if (s_idx == FRAME_LEN) {
        if (process_frame()) {
            s_idx = 0;
        } else {
            resync();
        }
    }
}

/* ------------------------------------------------------------------ */
/* RX task                                                             */
/* ------------------------------------------------------------------ */
static void rx_task(void *arg)
{
    (void)arg;
    uart_event_t ev;
    uint8_t chunk[64];
#if PMS_DEBUG_LOG
    int64_t last_log = esp_timer_get_time();
#endif
    while (true) {
#if PMS_DEBUG_LOG
        int64_t now = esp_timer_get_time();
        if (now - last_log >= (int64_t)PMS_DEBUG_LOG_MS * 1000) {
            last_log = now;
            pms7003_stats_t st;
            pms7003_get_stats(&st);
            char hex[sizeof(s_last) * 3 + 1] = "";
            uint32_t k = s_bytes < sizeof(s_last) ? s_bytes : sizeof(s_last);
            for (uint32_t i = 0; i < k; i++) {
                snprintf(&hex[i * 3], 4, "%02X ",
                         s_last[(s_bytes - k + i) % sizeof(s_last)]);
            }
            ESP_LOGI(TAG, "diag: bytes=%lu ok=%lu cks_err=%lu len_err=%lu ovf=%lu last=%s",
                     (unsigned long)s_bytes, (unsigned long)st.frames_ok,
                     (unsigned long)st.checksum_err, (unsigned long)st.len_err,
                     (unsigned long)st.overflow, k ? hex : "-");
        }
        if (xQueueReceive(s_events, &ev, pdMS_TO_TICKS(1000)) != pdTRUE) {
            continue;
        }
#else
        if (xQueueReceive(s_events, &ev, portMAX_DELAY) != pdTRUE) {
            continue;
        }
#endif
        switch (ev.type) {
        case UART_DATA: {
            portENTER_CRITICAL(&s_lock);
            bool reset_p = s_reset_parser;
            s_reset_parser = false;
            portEXIT_CRITICAL(&s_lock);
            if (reset_p) {
                s_idx = 0;
            }
            size_t left = ev.size;
            while (left > 0) {
                int want = left > sizeof(chunk) ? (int)sizeof(chunk) : (int)left;
                int n = uart_read_bytes(s_cfg.uart_port, chunk, want, 0);
                if (n <= 0) {
                    break;
                }
                for (int i = 0; i < n; i++) {
                    feed(chunk[i]);
                }
                left -= (size_t)n;
            }
            break;
        }
        case UART_FIFO_OVF:
        case UART_BUFFER_FULL:
            /* Data was lost: drop what is buffered and start a fresh frame. */
            portENTER_CRITICAL(&s_lock);
            s_stats.overflow++;
            portEXIT_CRITICAL(&s_lock);
            uart_flush_input(s_cfg.uart_port);
            xQueueReset(s_events);
            s_idx = 0;
            ESP_LOGW(TAG, "UART overflow, buffer flushed");
            break;
        default:
            /* UART_FRAME_ERR / UART_BREAK (e.g. RX floating while the sensor
             * is unplugged): the frame checks reject any bad bytes. */
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */
esp_err_t pms7003_init(const pms7003_config_t *cfg)
{
    s_cfg = *cfg;
    uart_port_t port = (uart_port_t)cfg->uart_port;

    const uart_config_t uc = {
        .baud_rate = cfg->baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,       /* DS Appendix I: check bit None */
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,     /* APB 80 MHz on ESP32 */
    };
    /* tx buffer 0: uart_write_bytes() blocks until the 7 command bytes are
     * in the FIFO (uart.h). Queue: needed to see FIFO/ring-buffer overflow. */
    esp_err_t err = uart_driver_install(port, cfg->rx_buf_bytes, 0, EVENT_QUEUE_LEN, &s_events, 0);
    if (err == ESP_OK) {
        err = uart_param_config(port, &uc);
    }
    if (err == ESP_OK) {
        err = uart_set_pin(port, cfg->tx_gpio, cfg->rx_gpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    if (err == ESP_OK) {
        /* uart_set_pin() enables no pull-up on RX: without one GPIO16 floats
         * when the sensor is unplugged (45 kOhm, WROOM-32 DS Table 14 p27). */
        err = gpio_pullup_en((gpio_num_t)cfg->rx_gpio);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "UART%d setup failed: %s", cfg->uart_port, esp_err_to_name(err));
        uart_driver_delete(port);
        return err;
    }

    s_init_us = esp_timer_get_time();
    s_last_valid_us = s_init_us;
    s_running = true;
    if (xTaskCreate(rx_task, "pms_rx", TASK_STACK, NULL, TASK_PRIO, NULL) != pdPASS) {
        s_running = false;
        uart_driver_delete(port);
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "UART%d %d baud, RX GPIO%d, TX GPIO%d, warm-up %d s",
             cfg->uart_port, cfg->baud, cfg->rx_gpio, cfg->tx_gpio, cfg->warmup_s);
    return ESP_OK;
}

void pms7003_take(pms7003_avg_t *out)
{
    uint32_t pm[3];
    uint32_t cnt[PMS7003_N_COUNTS];
    uint16_t n;
    int64_t now = esp_timer_get_time();

    portENTER_CRITICAL(&s_lock);
    out->st = state_now_locked(now);
    n = s_n;
    memcpy(pm, s_sum_pm, sizeof(pm));
    memcpy(cnt, s_sum_cnt, sizeof(cnt));
    memset(s_sum_pm, 0, sizeof(s_sum_pm));
    memset(s_sum_cnt, 0, sizeof(s_sum_cnt));
    s_n = 0;
    portEXIT_CRITICAL(&s_lock);

    out->n = n;
    if (n == 0) {
        out->pm1 = out->pm25 = out->pm10 = 0;
        memset(out->counts, 0, sizeof(out->counts));
        return;
    }
    out->pm1 = (uint16_t)((pm[0] + n / 2) / n);
    out->pm25 = (uint16_t)((pm[1] + n / 2) / n);
    out->pm10 = (uint16_t)((pm[2] + n / 2) / n);
    for (int i = 0; i < PMS7003_N_COUNTS; i++) {
        out->counts[i] = (cnt[i] + n / 2) / n;
    }
}

void pms7003_restart_warmup(void)
{
    int64_t now = esp_timer_get_time();
    if (s_running) {
        uart_flush_input(s_cfg.uart_port);
    }
    portENTER_CRITICAL(&s_lock);
    s_init_us = now;
    s_last_valid_us = now;
    s_reset_parser = true;
    memset(s_sum_pm, 0, sizeof(s_sum_pm));
    memset(s_sum_cnt, 0, sizeof(s_sum_cnt));
    s_n = 0;
    portEXIT_CRITICAL(&s_lock);
}

void pms7003_get_stats(pms7003_stats_t *out)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    *out = s_stats;
    out->st = state_now_locked(now);
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t pms7003_send_cmd(uint8_t cmd, uint16_t data)
{
    if (!s_running) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t b[7] = { 0x42, 0x4D, cmd, (uint8_t)(data >> 8), (uint8_t)data, 0, 0 };
    uint16_t lrc = 0;
    for (int i = 0; i < 5; i++) {
        lrc += b[i];
    }
    b[5] = (uint8_t)(lrc >> 8);
    b[6] = (uint8_t)lrc;
    return uart_write_bytes(s_cfg.uart_port, b, sizeof(b)) == (int)sizeof(b) ? ESP_OK : ESP_FAIL;
}
