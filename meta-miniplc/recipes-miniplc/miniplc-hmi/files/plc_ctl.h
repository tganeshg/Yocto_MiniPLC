/**
 * @file plc_ctl.h
 * Commands to plc-runtime ("run", "stop", "reset", and "set" / "toggle" of a PLC
 * variable from Screens) from the touchscreen. The answer
 * can take seconds, so a thread waits for it and the screen never does.
 */
#ifndef PLC_CTL_H
#define PLC_CTL_H

#include <stddef.h>

typedef enum { PC_IDLE = 0, PC_BUSY, PC_OK, PC_ERROR } pc_state_t;

/* Send it. 0, or -1: the one before has not been answered yet. */
int pc_send(const char *cmd);
/* How it is going. PC_OK and PC_ERROR (text in msg) are reported once, then PC_IDLE. */
pc_state_t pc_poll(char *msg, size_t n);

#endif
