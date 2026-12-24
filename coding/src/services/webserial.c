/*
 * webserial.c - Command RX task + JSON-line TX helpers (see webserial.h).
 *
 * RX: a small FreeRTOS task reads bytes from the console UART, builds lines
 * and pushes complete lines into a queue. The main loop pops them with
 * webserial_get_line() and does all I2C work itself, so the SCD41 and the
 * OLED are never accessed from two tasks at once.
 *
 * TX: plain printf() to stdout (the console UART), then fflush().
 */
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "app_config.h"
#include "webserial.h"

static const char *TAG = "ws";

#define WS_UART          ((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM)
/* RX ring buffer must be larger than the 128-byte hardware FIFO (uart.h). */
#define WS_RX_BUF_BYTES  512
#define WS_QUEUE_LEN     4      /* lines waiting for the main loop */
#define WS_TASK_STACK    3072
#define WS_TASK_PRIO     5

typedef struct {
    char text[APP_CMD_MAX_LEN];
} ws_line_t;

static QueueHandle_t s_lines;

static void rx_task(void *arg)
{
    (void)arg;
    ws_line_t line;
    size_t len = 0;
    bool overflow = false;
    uint8_t chunk[32];

    while (true) {
        int n = uart_read_bytes(WS_UART, chunk, sizeof(chunk), pdMS_TO_TICKS(50));
        for (int i = 0; i < n; i++) {
            char c = (char)chunk[i];
            if (c == '\r') {
                continue;
            }
            if (c == '\n') {
                if (len > 0 && !overflow) {
                    line.text[len] = '\0';
                    if (xQueueSend(s_lines, &line, 0) != pdTRUE) {
                        ESP_LOGW(TAG, "command queue full, line dropped");
                    }
                } else if (overflow) {
                    ESP_LOGW(TAG, "command longer than %d chars, dropped", APP_CMD_MAX_LEN - 1);
                    snprintf(line.text, sizeof(line.text), "%s", WEBSERIAL_OVERFLOW_LINE);
                    xQueueSend(s_lines, &line, 0);
                }
                len = 0;
                overflow = false;
                continue;
            }
            if (len < APP_CMD_MAX_LEN - 1) {
                line.text[len++] = c;
            } else {
                overflow = true;
            }
        }
    }
}

esp_err_t webserial_init(void)
{
    s_lines = xQueueCreate(WS_QUEUE_LEN, sizeof(ws_line_t));
    if (s_lines == NULL) {
        return ESP_ERR_NO_MEM;
    }
    /* TX buffer 0: printf keeps writing through the console VFS path. */
    esp_err_t err = uart_driver_install(WS_UART, WS_RX_BUF_BYTES, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_driver_install: %s", esp_err_to_name(err));
        return err;
    }
    if (xTaskCreate(rx_task, "ws_rx", WS_TASK_STACK, NULL, WS_TASK_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool webserial_get_line(char *buf)
{
    ws_line_t line;
    if (s_lines == NULL || xQueueReceive(s_lines, &line, 0) != pdTRUE) {
        return false;
    }
    memcpy(buf, line.text, APP_CMD_MAX_LEN);
    return true;
}

/* ------------------------------------------------------------------ */
/* TX                                                                  */
/* ------------------------------------------------------------------ */
/* Copy s into a JSON string body: keep printable ASCII, drop '"' and '\'. */
static void json_safe(char *dst, size_t size, const char *s)
{
    size_t j = 0;
    for (; s && *s && j + 1 < size; s++) {
        if (*s >= 0x20 && *s <= 0x7E && *s != '"' && *s != '\\') {
            dst[j++] = *s;
        }
    }
    dst[j] = '\0';
}

void ws_send_hello(const char *mode)
{
    printf("@{\"t\":\"hello\",\"fw\":\"%s\",\"mode\":\"%s\"}\n", APP_FW_NAME, mode);
    fflush(stdout);
}

void ws_send_data(int64_t ms, int64_t lab_ms, const scd41_meas_t *m)
{
    printf("@{\"t\":\"d\",\"ms\":%lld,\"lab_ms\":%lld,\"co2\":%u,\"temp\":%.2f,\"rh\":%.2f}\n",
           (long long)ms, (long long)lab_ms, m->co2_ppm, m->temp_c, m->rh_pct);
    fflush(stdout);
}

void ws_send_pm(int64_t ms, int64_t lab_ms, const pms7003_avg_t *a)
{
    const char *st = pms7003_state_name(a->st);
    if (a->n == 0) {
        printf("@{\"t\":\"pm\",\"ms\":%lld,\"lab_ms\":%lld,\"st\":\"%s\",\"n\":0,"
               "\"pm1\":null,\"pm25\":null,\"pm10\":null,\"c\":null}\n",
               (long long)ms, (long long)lab_ms, st);
    } else {
        const uint32_t *c = a->counts;
        printf("@{\"t\":\"pm\",\"ms\":%lld,\"lab_ms\":%lld,\"st\":\"%s\",\"n\":%u,"
               "\"pm1\":%u,\"pm25\":%u,\"pm10\":%u,\"c\":[%lu,%lu,%lu,%lu,%lu,%lu]}\n",
               (long long)ms, (long long)lab_ms, st, a->n, a->pm1, a->pm25, a->pm10,
               (unsigned long)c[0], (unsigned long)c[1], (unsigned long)c[2],
               (unsigned long)c[3], (unsigned long)c[4], (unsigned long)c[5]);
    }
    fflush(stdout);
}

void ws_send_event(int64_t ms, int64_t lab_ms, const char *code)
{
    char c[24];
    json_safe(c, sizeof(c), code);
    printf("@{\"t\":\"ev\",\"ms\":%lld,\"lab_ms\":%lld,\"code\":\"%s\"}\n",
           (long long)ms, (long long)lab_ms, c);
    fflush(stdout);
}

void ws_send_ack(int id, bool ok, const char *msg)
{
    char m[64];
    json_safe(m, sizeof(m), msg);
    printf("@{\"t\":\"ack\",\"id\":%d,\"ok\":%s,\"msg\":\"%s\"}\n", id, ok ? "true" : "false", m);
    fflush(stdout);
}

void ws_send_status(const ws_status_t *st)
{
    char lab[16];
    json_safe(lab, sizeof(lab), st->lab);
    printf("@{\"t\":\"st\",\"fw\":\"%s\",\"serial\":\"%012llX\",\"mode\":\"%s\",\"period_s\":%d,"
           "\"offset\":%.2f,\"asc\":%d,\"alt\":%d,\"lab\":\"%s\",\"lab_ms\":%lld,\"run_s\":%lld,"
           "\"pm_st\":\"%s\",\"pm_ok\":%lu,\"pm_err\":%lu,\"pm_ovf\":%lu}\n",
           APP_FW_NAME, (unsigned long long)st->serial, st->mode, st->period_s,
           st->offset_c, st->asc ? 1 : 0, st->altitude_m, lab,
           (long long)st->lab_ms, (long long)st->run_s,
           pms7003_state_name(st->pm.st), (unsigned long)st->pm.frames_ok,
           (unsigned long)(st->pm.checksum_err + st->pm.len_err),
           (unsigned long)st->pm.overflow);
    fflush(stdout);
}
