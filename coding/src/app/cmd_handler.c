/*
 * cmd_handler.c - Parser and dispatcher for Web Serial commands.
 */
#include "cmd_handler.h"
#include "app_config.h"

#if APP_WEBSERIAL_PROTO
#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lab_mgr.h"
#include "sensor_mgr.h"
#include "ui.h"
#include "webserial.h"

static void send_status(void)
{
    ws_status_t st = {
        .lab = lab_mgr_current(),
        .lab_ms = lab_mgr_elapsed_ms(),
    };
    sensor_mgr_fill_status(&st);
    ws_send_status(&st);
}

/* MARK codes: 1-10 chars of A-Z, 0-9, '_' (also safe for the 5x7 font). */
static bool valid_code(const char *c)
{
    size_t n = strlen(c);
    if (n == 0 || n > 10) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!(isupper((unsigned char)c[i]) || isdigit((unsigned char)c[i]) || c[i] == '_')) {
            return false;
        }
    }
    return true;
}

static void uppercase(char *s)
{
    if (!s) {
        return;
    }
    for (char *p = s; *p; p++) {
        *p = (char)toupper((unsigned char)*p);
    }
}

static void handle_command(char *line)
{
    char *save = NULL;
    char *tok_id = strtok_r(line, " ", &save);
    char *cmd = strtok_r(NULL, " ", &save);
    char *a1 = strtok_r(NULL, " ", &save);
    char *end = NULL;
    if (tok_id && strcmp(tok_id, WEBSERIAL_OVERFLOW_LINE) == 0) {
        ws_send_ack(-1, false, "lenh qua dai, bi bo qua");
        return;
    }
    long id_l = tok_id ? strtol(tok_id, &end, 10) : -1;
    int id = (id_l >= 0 && id_l <= 1000000000L) ? (int)id_l : -1;
    if (tok_id == NULL || *end != '\0' || id < 0 || cmd == NULL) {
        ws_send_ack(-1, false, "cu phap: <id> <CMD> [args]");
        return;
    }
    uppercase(cmd);
    uppercase(a1);
    char *a2 = strtok_r(NULL, " ", &save);
    uppercase(a2);

    if (strcmp(cmd, "PING") == 0) {
        ws_send_ack(id, true, "pong");

    } else if (strcmp(cmd, "STATUS") == 0) {
        send_status();
        ws_send_ack(id, true, "status");

    } else if (strcmp(cmd, "LAB") == 0 && a1 && strcmp(a1, "START") == 0) {
        if (!lab_mgr_start(a2)) {
            ws_send_ack(id, false, "lab: DOOR | YEAST | DUST | FREE | NIGHT");
            return;
        }
        ws_send_ack(id, true, lab_mgr_current());
        sensor_mgr_redraw();

    } else if (strcmp(cmd, "LAB") == 0 && a1 && strcmp(a1, "STOP") == 0) {
        lab_mgr_stop();
        ws_send_ack(id, true, "lab stopped");
        sensor_mgr_redraw();

    } else if (strcmp(cmd, "RESET") == 0) {
        esp_err_t err = sensor_mgr_soft_reset();
        ws_send_event(lab_mgr_now_ms(), lab_mgr_elapsed_ms(), "RESET");
        ws_send_ack(id, err == ESP_OK, err == ESP_OK ? "sensors reset" : "reset: loi SCD41 I2C");
        sensor_mgr_redraw();

    } else if (strcmp(cmd, "MARK") == 0) {
        if (a1 == NULL || !valid_code(a1)) {
            ws_send_ack(id, false, "MARK: 1-10 ky tu A-Z 0-9 _");
            return;
        }
        int64_t lm = lab_mgr_elapsed_ms();
        ws_send_event(lab_mgr_now_ms(), lm, a1);
        char l3[24];
        if (lm >= 0) {
            snprintf(l3, sizeof(l3), "t = %lld s", (long long)(lm / 1000));
        } else {
            snprintf(l3, sizeof(l3), "(chua bat dau lab)");
        }
        /* Stays until the next reading redraws the main screen (<= period). */
        ui_show_message("MOC", a1, l3);
        ws_send_ack(id, true, a1);

    } else if (strcmp(cmd, "MODE") == 0) {
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
        ws_send_ack(id, false, "MODE: firmware build o che do single shot");
#else
        bool want_lp;
        if (a1 && strcmp(a1, "FAST") == 0) {
            want_lp = false;
        } else if (a1 && strcmp(a1, "LP") == 0) {
            want_lp = true;
        } else {
            ws_send_ack(id, false, "MODE: FAST | LP");
            return;
        }
        if (sensor_mgr_set_low_power(want_lp) != ESP_OK) {
            ws_send_ack(id, false, "MODE: loi I2C khi start");
            return;
        }
        ws_send_ack(id, true, sensor_mgr_mode_name());
        send_status();
#endif

    } else if (strcmp(cmd, "FRC") == 0) {
#if SCD41_MODE == SCD41_MODE_SINGLE_SHOT
        /* The 3-min-in-mode rule (sec 3.7.1 p12) is for continuous operation;
         * refuse rather than guess what it means between single shots. */
        ws_send_ack(id, false, "FRC: khong ho tro o che do single shot");
        return;
#endif
        long target = FRC_TARGET_PPM;
        if (a1) {
            target = strtol(a1, &end, 10);
            if (*end != '\0') {
                target = -1;
            }
        }
        if (target < FRC_TARGET_MIN_PPM || target > FRC_TARGET_MAX_PPM) {
            char m[48];
            snprintf(m, sizeof(m), "FRC: ppm trong %d-%d", FRC_TARGET_MIN_PPM, FRC_TARGET_MAX_PPM);
            ws_send_ack(id, false, m);
            return;
        }
        char why[64];
        bool ok = sensor_mgr_run_frc((uint16_t)target, why, sizeof(why));
        ws_send_ack(id, ok, why);

    /*
     * Later (not implemented): PMS7003 power/mode from the web, e.g.
     *   "PM SLEEP"   -> pms7003_send_cmd(PMS7003_CMD_SLEEP, 0x0000)
     *   "PM WAKE"    -> pms7003_send_cmd(PMS7003_CMD_SLEEP, 0x0001) + restart
     *                   the 30 s warm-up (DS Circuit Attentions 4 p10)
     *   "PM PASSIVE" -> pms7003_send_cmd(PMS7003_CMD_MODE, 0x0000) and send
     *                   PMS7003_CMD_READ once per PM_REPORT_MS in the main loop
     *   "PM ACTIVE"  -> pms7003_send_cmd(PMS7003_CMD_MODE, 0x0001)
     * Add one "else if (strcmp(cmd, "PM") == 0)" branch before the final
     * "else" below, a button in
     * web/index.html (data-proto) and the same command in web/js/sim.js.
     */
    } else {
        ws_send_ack(id, false, "lenh khong ho tro");
    }
}

void cmd_handler_poll(void)
{
    char line[APP_CMD_MAX_LEN];
    if (webserial_get_line(line)) {
        handle_command(line);
    }
}
#else
void cmd_handler_poll(void)
{
}
#endif
