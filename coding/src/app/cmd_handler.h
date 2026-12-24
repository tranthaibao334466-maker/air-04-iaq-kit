/*
 * cmd_handler.h - Parser and dispatcher for Web Serial commands.
 *
 * Protocol: "<id> <CMD> [args]" (see coding/web/README.md).
 * Runs in the main loop only so I2C access remains single-task.
 */
#pragma once

/* Pop and execute at most one queued Web Serial command line (no-op if disabled). */
void cmd_handler_poll(void);
