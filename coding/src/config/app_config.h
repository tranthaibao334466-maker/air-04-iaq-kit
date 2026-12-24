/*
 * app_config.h - Every tunable parameter of the ESP32 + SCD41 + PMS7003 + SSD1306 demo.
 *
 * [Tham khao] Learning/simulation exercise. Hardware is NOT locked in
 * decisions.md. Each macro below says what it changes on the bench and
 * what you can measure when you change it.
 *
 * Wiring (design A - one shared I2C bus, 100 kHz):
 *   ESP32 DevKit 30-pin   SCD41 module   OLED module (4-pin)
 *   3V3  ---------------- VCC ---------- VCC
 *   GND  ---------------- GND ---------- GND
 *   GPIO21 (SDA) -------- SDA ---------- SDA
 *   GPIO22 (SCL) -------- SCL ---------- SCL
 *   GPIO0  = on-board BOOT button (no wiring needed)
 *
 * Pull-ups: target effective value 1.5 - 2.2 kOhm per line (see the chat
 * design, section 5). The SSD1306 needs rise time t_R <= 300 ns
 * (SSD1306 datasheet rev 1.1, Table 13-6, p54).
 *
 * PMS7003 particle sensor (UART2, 4 wires, design B in
 * notes/week-05/esp32-pms7003-uart-connection.md):
 *   ESP32 DevKit          PMS7003 adapter board (sensor pin)
 *   5V / VIN ------------ VCC (PIN1, PIN2)   + 100 nF and 10-22 uF to GND near the board
 *   GND ----------------- GND (PIN3, PIN4)
 *   GPIO16 (RX2) --1k---- TX  (PIN9)
 *   GPIO17 (TX2) --1k---- RX  (PIN7)
 *   (open)                SET (PIN10), RST (PIN5): pulled up inside the sensor
 * Before connecting: power the sensor alone and check its TX idles at
 * ~3.3 V (never ~5 V), and VCC >= 4.5 V with the fan running.
 */
#pragma once

/* ------------------------------------------------------------------ */
/* 1. I2C bus                                                          */
/* ------------------------------------------------------------------ */
#define APP_I2C_PORT            0       /* I2C controller 0 (ESP32 has 2) */
#define APP_I2C_SDA_GPIO        21      /* not a strapping pin (WROOM-32 DS Table 3 p11) */
#define APP_I2C_SCL_GPIO        22

/*
 * SCL frequency for BOTH devices.
 * 100 kHz = SCD41 maximum in datasheet v1.1 (Table 7 p6, "standard mode").
 * UM10204 sec 5.1 p33: Standard-mode devices must not sit on a Fast-mode bus,
 * so do NOT raise this to 400 kHz while the SCD41 is on the same bus.
 * Experiment: try 50 kHz -> OLED flush time doubles (measure with a logic analyser).
 */
#define APP_I2C_FREQ_HZ         100000

/*
 * ESP32 internal pull-up (~45 kOhm, WROOM-32 DS Table 14 p27).
 * Far too weak alone: t_r = 1.386 * 45k * 60pF ~ 3.7 us (> 300 ns limit).
 * Keep 0. Experiment: set 1 with NO external/module pull-ups and look at the
 * slow edges on a scope (expect NACK/garbage on the OLED).
 */
#define APP_I2C_INTERNAL_PULLUP 0

/* Glitch filter in APB cycles (12.5 ns each). 7 = ESP-IDF recommended value. */
#define APP_I2C_GLITCH_CNT      7

/*
 * Transaction timeouts in ms. FreeRTOS tick = 10 ms (CONFIG_FREERTOS_HZ=100),
 * so values are rounded to ticks. OLED flush of 1025 bytes ~ 95 ms at 100 kHz,
 * so 300 ms leaves ~3x margin. Lower values -> spurious timeouts.
 */
#define APP_I2C_TIMEOUT_SCD41_MS 50
#define APP_I2C_TIMEOUT_OLED_MS  300

/* Consecutive I2C failures before a bus reset + device re-init. */
#define APP_I2C_ERR_RESET_THRESHOLD 3

/* ------------------------------------------------------------------ */
/* 2. SCD41                                                            */
/* ------------------------------------------------------------------ */
#define SCD41_I2C_ADDR          0x62    /* fixed (SCD41 DS Table 8 p7) */

/*
 * Measurement mode. Change and compare response speed, current and
 * self-heating (SCD41 DS Table 4 p4, @3.3 V):
 *   SCD41_MODE_PERIODIC           new value every 5 s,  ~15 mA avg  (default)
 *   SCD41_MODE_LOW_POWER_PERIODIC new value every ~30 s, ~3.2 mA avg,
 *                                 less self-heating -> best T/RH accuracy (sec 3.8 p14)
 *   SCD41_MODE_SINGLE_SHOT        ESP32 asks for one reading every
 *                                 SCD41_SINGLE_SHOT_INTERVAL_S (5 s busy each time).
 *                                 First 2 readings after power-up are discarded (sec 3.10 p17).
 * Tip: measure the 3V3 current with a USB power meter or a shunt + scope
 * (peak ~175 mA during each IR pulse).
 */
#define SCD41_MODE_PERIODIC            0
#define SCD41_MODE_LOW_POWER_PERIODIC  1
#define SCD41_MODE_SINGLE_SHOT         2
/* Guarded so a test build can override it, e.g. build_flags = -DSCD41_MODE=2 */
#ifndef SCD41_MODE
#define SCD41_MODE                     SCD41_MODE_PERIODIC
#endif

#define SCD41_SINGLE_SHOT_INTERVAL_S   60   /* only for SINGLE_SHOT mode, >= 6 */

/*
 * Temperature offset in deg C (affects T and RH only, not CO2; sec 3.6.1 p10).
 * Factory default 4.0. Calibrate: offset_new = T_scd41 - T_reference + offset_old
 * (Eq. 1, p10) after the device reaches thermal equilibrium.
 * Written to RAM on every boot (no EEPROM wear).
 */
#define SCD41_TEMP_OFFSET_C     4.0f

/*
 * Altitude compensation in metres above sea level (Table 15 p11).
 * 0 = sea level. Hanoi/HCMC ~ 10 m. Wrong altitude -> CO2 bias.
 */
#define SCD41_ALTITUDE_M        10

/*
 * Automatic self-calibration (ASC). 1 = on (factory default, sec 3.7.2 p13).
 * ASC assumes the sensor sees ~400 ppm fresh air at least once a week.
 * In a closed classroom that never airs out, ASC can drift -> set 0 and use FRC.
 */
#define SCD41_ASC_ENABLE        1

/*
 * 1 = call persist_settings after writing offset/altitude/ASC.
 * EEPROM is guaranteed for only >= 2000 writes (sec 3.9.1 p15): keep 0.
 */
#define SCD41_PERSIST_SETTINGS  0

/* ------------------------------------------------------------------ */
/* 3. Forced recalibration (FRC) via BOOT button                       */
/* ------------------------------------------------------------------ */
#define APP_BUTTON_GPIO         0       /* BOOT button on the DevKit */
#define FRC_HOLD_MS             3000    /* hold time to trigger FRC */
/* Released before this = short press -> next OLED page. Held longer = the
 * FRC countdown appears (release before FRC_HOLD_MS cancels). */
#define BTN_CLICK_MAX_MS        600
#define FRC_TARGET_PPM          420     /* outdoor fresh air reference [Gia dinh] */
/* Sensor must run > 3 min in its mode before FRC (sec 3.7.1 p12). */
#define FRC_MIN_RUN_S           180
/* Range accepted for "FRC <ppm>" from the web page. 400 ppm ~ outdoor air;
 * a higher target only makes sense next to a trusted reference meter. */
#define FRC_TARGET_MIN_PPM      400
#define FRC_TARGET_MAX_PPM      2000

/* ------------------------------------------------------------------ */
/* 4. SSD1306 OLED                                                     */
/* ------------------------------------------------------------------ */
/* 0x3C (SA0 = 0) or 0x3D (SA0 = 1), SSD1306 DS sec 8.1.5 p19-20.
 * Modules printed "0x78" use 8-bit notation = 0x3C. */
#define OLED_I2C_ADDR           0x3C

/*
 * First visible RAM column. 2 = SH1106 controller (132-column RAM; the
 * user's working AIQ_propotype driver writes from column 2 on this module),
 * 0 = genuine SSD1306. If the picture is shifted 2 px with a garbage strip
 * at one edge, switch this value.
 */
#define OLED_COLUMN_OFFSET      2

/*
 * Contrast 0x00-0xFF (reset 0x7F, Table 9-1 p28). Segment current is
 * proportional (I_SEG = contrast/256 * IREF * 8, sec 8.8 p26).
 * Experiment: 0x10 vs 0xFF -> measure module current and readability.
 */
#define OLED_CONTRAST           0x7F

/* Pre-charge period: low nibble = phase 1, high nibble = phase 2 (DCLK units).
 * Reset 0x22, many modules use 0xF1 with the internal charge pump (p32, p40). */
#define OLED_PRECHARGE          0xF1

/* VCOMH deselect level: 0x00 ~0.65 Vcc, 0x20 ~0.77 Vcc (reset), 0x30 ~0.83 Vcc (p43). */
#define OLED_VCOMH              0x20

/*
 * Display clock: high nibble = oscillator freq, low nibble = divide ratio - 1.
 * 0x80 = reset value. Frame rate = F_osc / (D * K * MUX) ~ 107 Hz (p22).
 * Experiment: 0xF0 (faster) vs 0x00 (slower) -> flicker on phone camera.
 */
#define OLED_CLOCK_DIV          0x80

/*
 * Internal charge pump: 0x14 = on (generic 4-pin modules have no external
 * 7-15 V panel supply). [UNCITED] Command 0x8D is not in the local SSD1306
 * rev 1.1 datasheet; it comes from the later Solomon charge-pump app note.
 * Use 0x10 only on modules with an external VCC.
 */
#define OLED_CHARGE_PUMP        0x14

/* ------------------------------------------------------------------ */
/* 5. Display / chart / logging                                        */
/* ------------------------------------------------------------------ */
/*
 * Chart: 128 columns. Each column = CHART_SAMPLES_PER_POINT readings.
 * 1 -> 128 x 5 s ~ 10.7 min window (default). 3 -> ~32 min.
 */
#define CHART_SAMPLES_PER_POINT 1
#define CHART_MIN_SPAN_PPM      200     /* autoscale never zooms tighter than this */

/*
 * CO2 level labels [Gia dinh - thay bang nguon chinh thuc]. Thresholds are
 * teaching aids, NOT health/medical limits. Replace with a cited guideline
 * before using in a lab handout.
 */
#define CO2_LEVEL_GOOD_MAX      800
#define CO2_LEVEL_MID_MAX       1200

/*
 * 1 = two-way link with the browser dashboard (coding/web/, Web Serial):
 * each reading goes out as "@{json}" and the ESP32 accepts commands
 * (LAB, MARK, MODE, STATUS, FRC). See coding/web/README.md.
 * 0 = no command input; only the optional CSV below.
 */
#define APP_WEBSERIAL_PROTO     1

/* Name/version reported in the "hello" and "st" messages. */
#define APP_FW_NAME             "iaq-ws/0.1"

/* Longest accepted command line incl. terminator. Longer lines are dropped. */
#define APP_CMD_MAX_LEN         64

/*
 * 1 = also print plain CSV lines "t_s,co2_ppm,temp_c,rh_pct" (115200).
 * Off by default when the web protocol is on, to keep the stream clean;
 * the web page can still read these lines in view-only mode.
 */
#if APP_WEBSERIAL_PROTO
#define APP_CSV_LOG             0
#else
#define APP_CSV_LOG             1
#endif

/* Data-ready poll period (ms). Shorter = lower latency, more bus traffic. */
#define APP_POLL_MS             1000

/* ------------------------------------------------------------------ */
/* 6. PMS7003 particle sensor (UART2)                                  */
/* ------------------------------------------------------------------ */
/* 0 = build without the PM sensor (pages and web show "--", st "off"). */
#ifndef PMS_ENABLE
#define PMS_ENABLE              1
#endif

#define PMS_UART_PORT           2       /* UART_NUM_2; UART0 = console/Web Serial */
/* U2RXD / U2TXD default pins (WROOM-32 DS Table 2 p9), not strapping pins
 * (Table 3 p11). WROOM-32 only: on WROVER modules GPIO16/17 belong to PSRAM. */
#define PMS_RX_GPIO             16      /* <- sensor TX (PIN9) */
#define PMS_TX_GPIO             17      /* -> sensor RX (PIN7), only for commands */
#define PMS_BAUD                9600    /* 8N1, no parity (DS Appendix I) */

/*
 * Driver ring buffer (> 128-byte FIFO). Worst case the sensor sends
 * 5 frames/s x 32 B = 160 B/s (DS "Output result" p4); the pms_rx task
 * empties it continuously, so 1024 B is ~6 s of margin.
 * Experiment: set 256 and watch "pm_ovf" in STATUS while running FRC.
 */
#define PMS_RX_BUF_BYTES        1024

/*
 * Frames are discarded for this long after boot. DS Circuit Attentions 4
 * p10 gives 30 s after wake-up from sleep; using it after power-up too is
 * [Suy luan]. A board reset by the web page (DTR/RTS) restarts it.
 */
#define PMS_WARMUP_S            30

/* No valid frame for this long -> "nodata" (~4 frames at the 2.3 s stable interval). */
#define PMS_NODATA_S            10

/* Bench diagnostic: every PMS_DEBUG_LOG_MS the pms_rx task logs bytes
 * received, frames ok / checksum / length / overflow counts and the last
 * 8 raw bytes (shown in the web "Nhat ky serial"). bytes=0 -> nothing on
 * GPIO16 (wiring, power, pin label); bytes>0 but ok=0 -> bad frames
 * (baud, noise). A healthy sensor sends ~14 bytes/s (32 B per 0.2-2.3 s,
 * DS Appendix I). 0 = off. */
#define PMS_DEBUG_LOG           1
#define PMS_DEBUG_LOG_MS        10000

/* Period of the "pm" message, the OLED PM values and one PM chart point.
 * Each message is the mean of all valid frames in the period. */
#define PM_REPORT_MS            5000

/* PM2.5 chart on the OLED: autoscale never zooms tighter than this (ug/m3). */
#define PM_CHART_MIN_SPAN       10

/* ------------------------------------------------------------------ */
/* 7. Overnight 8-hour test mode (LAB START NIGHT)                     */
/* ------------------------------------------------------------------ */
/*
 * Duration of one segment (seconds) and number of segments in an overnight
 * test run (default: 8 segments x 3600 s = 8 hours). At each segment boundary
 * (1h, 2h, ..., 7h) the firmware soft-resets both sensors so each 1-hour
 * segment starts independently without rebooting the ESP32 or dropping USB.
 * At 8h the firmware stops the lab automatically.
 * Experiment: set NIGHT_SEGMENT_S = 60 in a bench build to verify the hourly
 * reset cycle in 8 minutes.
 */
#ifndef NIGHT_SEGMENT_S
#define NIGHT_SEGMENT_S         3600
#endif
#ifndef NIGHT_SEGMENTS
#define NIGHT_SEGMENTS          8
#endif
/* How long PMS7003 stays in sleep (fan off) during an hourly soft reset (ms). */
#define PMS_RESET_SLEEP_MS      2000
