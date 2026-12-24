/*
 * button.h - BOOT button (GPIO0) hold detection.
 *
 * GPIO0 is a strapping pin (WROOM-32 DS Table 3 p11): holding it LOW while
 * pressing EN / plugging USB enters download mode (harmless, just release
 * and press EN). The DevKit auto-reset circuit (DTR/RTS) can also pull it
 * LOW when a serial tool opens the port, so the button is only "armed"
 * after GPIO0 has been seen HIGH once after boot.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BTN_IDLE,       /* not pressed */
    BTN_HOLDING,    /* pressed, hold time not reached yet */
    BTN_FIRED,      /* hold time reached (reported once per press) */
    BTN_CLICK,      /* released before BTN_CLICK_MAX_MS (reported once) */
} button_state_t;

void button_init(void);

/*
 * Call periodically. held_ms returns how long the current press lasted.
 * A press released before BTN_CLICK_MAX_MS gives BTN_CLICK on release;
 * a longer press released before hold_ms just ends (BTN_IDLE = cancel).
 */
button_state_t button_poll(uint32_t hold_ms, uint32_t *held_ms);
