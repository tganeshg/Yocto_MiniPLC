/*
 * Process frame shared by the protocol drivers (dlms-poller, modbus-poller): a
 * supervisor that forks a worker and restarts it, with backoff, if it dies.
 */
#ifndef DRIVER_MAIN_H
#define DRIVER_MAIN_H

#include <signal.h>

typedef struct {
    const char *name;          /* log prefix, "DLMS" */
    void (*init)(void);        /* in the worker, with the register pool open */
    void (*tick)(void);        /* every tick_ms (default 250 ms); may block while talking to a device */
    void (*deinit)(void);      /* clean stop */
    unsigned tick_ms;          /* 0 = 250 ms */
} driver_t;

/* Set in the worker when it has been asked to stop. Long loops check it. */
extern volatile sig_atomic_t driver_stop;

/* Runs until stopped; returns the exit code for main(). */
int driver_main(const driver_t *drv);

#endif
