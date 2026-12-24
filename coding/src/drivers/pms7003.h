/*
 * pms7003.h - Plantower PMS7003 particle sensor over UART (4 wires: 5V, GND,
 * TX, RX; SET and RESET left open, both pulled up inside the sensor,
 * PMS7003 DS V2.5 "Circuit Attentions" 2 p10).
 *
 * [Tham khao] Learning prototype. Design: notes/week-05/esp32-pms7003-uart-connection.md
 *
 * Data path:
 *   sensor (active mode, one 32-byte frame every 0.2-2.3 s, DS "Output result" p4)
 *     -> UART2 driver ring buffer -> task "pms_rx" (frame check)
 *     -> accumulator (spinlock) -> pms7003_take() from the main loop every 5 s
 *
 * The task touches only UART2 and its own data, never I2C, so the rule
 * "all I2C traffic stays in the main loop" in main.c still holds.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Number of particle-count channels: >0.3, >0.5, >1.0, >2.5, >5.0, >10 um per 0.1 L */
#define PMS7003_N_COUNTS 6

typedef enum {
    PMS7003_ST_OFF,      /* driver not running (init failed or PMS_ENABLE 0) */
    PMS7003_ST_WARMUP,   /* first PMS_WARMUP_S after init: frames are discarded */
    PMS7003_ST_OK,       /* a valid frame arrived within PMS_NODATA_S */
    PMS7003_ST_NODATA,   /* no valid frame for PMS_NODATA_S (unplugged, wiring, no power) */
} pms7003_state_t;

typedef struct {
    int uart_port;       /* e.g. UART_NUM_2 */
    int tx_gpio;         /* ESP32 TX -> sensor RX (PIN7) */
    int rx_gpio;         /* ESP32 RX <- sensor TX (PIN9) */
    int baud;            /* 9600 (DS Appendix I) */
    int rx_buf_bytes;    /* driver ring buffer, must be > 128 (UART FIFO) */
    int warmup_s;
    int nodata_s;
} pms7003_config_t;

/*
 * Average of the valid frames since the previous pms7003_take().
 * Values are the "atmospheric environment" set (Data4-6), ug/m3.
 * When n == 0 the values are meaningless (send null / show "--").
 */
typedef struct {
    pms7003_state_t st;
    uint16_t n;                          /* valid frames averaged */
    uint16_t pm1, pm25, pm10;            /* ug/m3, rounded mean */
    uint32_t counts[PMS7003_N_COUNTS];   /* particles per 0.1 L, rounded mean */
} pms7003_avg_t;

typedef struct {
    pms7003_state_t st;
    uint32_t frames_ok;
    uint32_t checksum_err;
    uint32_t len_err;
    uint32_t overflow;   /* UART_FIFO_OVF / UART_BUFFER_FULL events */
} pms7003_stats_t;

/* Install the UART driver, configure pins and start the "pms_rx" task. */
esp_err_t pms7003_init(const pms7003_config_t *cfg);

/* Copy the average since the last call and clear the accumulator. */
void pms7003_take(pms7003_avg_t *out);

/* Restart the warm-up timer (e.g. after waking from sleep) and clear partial sums. */
void pms7003_restart_warmup(void);

void pms7003_get_stats(pms7003_stats_t *out);

/* Short ASCII name of a state: "off" | "warmup" | "ok" | "nodata". */
const char *pms7003_state_name(pms7003_state_t st);

/*
 * Send one 7-byte host command: 0x42 0x4D CMD DATAH DATAL LRCH LRCL,
 * LRC = 16-bit sum of the first 5 bytes (DS Appendix II). Needs the ESP32 TX
 * wire (sensor PIN7). Call from the main loop only.
 *
 * Not used yet: the sensor stays in its power-up default, active mode.
 * How to use it later (DS Appendix II):
 *   Sleep  : pms7003_send_cmd(PMS7003_CMD_SLEEP, 0x0000)  fan stops, ~200 uA
 *   Wake up: pms7003_send_cmd(PMS7003_CMD_SLEEP, 0x0001)  then wait >= 30 s
 *            before trusting data (DS Circuit Attentions 4 p10): restart the
 *            warm-up timer (add a pms7003_restart_warmup() helper).
 *   Passive: pms7003_send_cmd(PMS7003_CMD_MODE, 0x0000), then every period
 *            pms7003_send_cmd(PMS7003_CMD_READ, 0x0000); the answer is the
 *            same 32-byte frame, so the parser in pms7003.c needs no change.
 *   Active : pms7003_send_cmd(PMS7003_CMD_MODE, 0x0001)
 * The answers to MODE/SLEEP are not documented in DS V2.5: check them with
 * a logic analyser before relying on them.
 */
#define PMS7003_CMD_READ   0xE2
#define PMS7003_CMD_MODE   0xE1
#define PMS7003_CMD_SLEEP  0xE4
esp_err_t pms7003_send_cmd(uint8_t cmd, uint16_t data);
