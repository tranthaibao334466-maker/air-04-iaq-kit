/*
 * webserial.h - Line protocol between the ESP32 and the browser dashboard
 * (coding/web/, Web Serial API) over the USB console UART (UART0, 115200).
 *
 * [Tham khao] Learning prototype. Protocol is described in coding/web/README.md.
 *
 *   Host -> ESP32 : "<id> <CMD> [args]\n"        (ASCII, <= APP_CMD_MAX_LEN)
 *   ESP32 -> Host : "@{json}\n"                   (one object per line)
 *
 * Every other line on the console (ESP_LOG, boot ROM text) does not start
 * with '@' and is ignored by the web page.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "scd41.h"
#include "pms7003.h"

/*
 * Line queued in place of a command that was longer than APP_CMD_MAX_LEN-1,
 * so the main loop can answer with a negative ack (id -1) instead of silence.
 */
#define WEBSERIAL_OVERFLOW_LINE "!OVF"

/* Install the UART driver on the console UART and start the RX task. */
esp_err_t webserial_init(void);

/*
 * Non-blocking: copy the next received command line (without '\n', '\r')
 * into buf (size >= APP_CMD_MAX_LEN). Returns false if no line is waiting.
 */
bool webserial_get_line(char *buf);

/* ---- Messages ESP32 -> host. All called from the main loop only. ---- */
void ws_send_hello(const char *mode);
void ws_send_data(int64_t ms, int64_t lab_ms, const scd41_meas_t *m);
/* "pm": 5 s mean of PMS7003 frames; values are null when a->n == 0. */
void ws_send_pm(int64_t ms, int64_t lab_ms, const pms7003_avg_t *a);
void ws_send_event(int64_t ms, int64_t lab_ms, const char *code);
void ws_send_ack(int id, bool ok, const char *msg);

typedef struct {
    uint64_t serial;
    const char *mode;      /* "fast" | "lp" | "single" */
    int period_s;
    float offset_c;
    bool asc;
    int altitude_m;
    const char *lab;       /* "" when no lab is running */
    int64_t lab_ms;        /* -1 when no lab is running */
    int64_t run_s;         /* seconds since the current mode started */
    pms7003_stats_t pm;    /* PMS7003 state and frame counters */
} ws_status_t;

void ws_send_status(const ws_status_t *st);
