/*
 * lab_mgr.h - Active lab session state and overnight 8-hour schedule.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Monotonic uptime in milliseconds (shared timestamp base for telemetry). */
int64_t lab_mgr_now_ms(void);

/* Active lab ID ("DOOR", "YEAST", "DUST", "FREE", "NIGHT"), or "" if idle. */
const char *lab_mgr_current(void);

/* Milliseconds since LAB START, or -1 when no lab is running. */
int64_t lab_mgr_elapsed_ms(void);

/*
 * Start a lab by uppercase ID (closes any previously running lab first).
 * Returns false if the ID is not recognized.
 */
bool lab_mgr_start(const char *id);

/* Stop the currently running lab (if any) and clear the OLED tag. */
void lab_mgr_stop(void);

/*
 * Overnight 8-hour scheduler: at each 1-hour boundary soft-reset both sensors
 * and emit HOUR_RESET; at 8h auto-stop the lab. No-op outside NIGHT lab or
 * when APP_WEBSERIAL_PROTO is 0.
 */
void lab_mgr_poll_night(void);
