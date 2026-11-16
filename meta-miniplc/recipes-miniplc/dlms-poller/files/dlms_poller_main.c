/**
 * @file dlms_poller_main.c
 * Entry point for the standalone dlms-poller process.
 *
 * This is the ONLY binary that links Gurux.DLMS.c (GPL-2.0), kept separate from
 * the MIT HMI so the GPL stays contained. It opens the shared register pool,
 * loads /etc/plc/dlms_master.json, and polls the meter, mirroring values and
 * status into the pool. The HMI and the web UI read those from the pool / the
 * config file -- they never link this process.
 *
 * Config changes: the firmware rewrites the JSON and restarts this service, so
 * there is no live-reload path here; a fresh start reloads the file.
 */

#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <mdcu_pool.h>

#include "dlms_master.h"

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) { (void)sig; g_stop = 1; }

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);

    if (mdcu_pool_open() != 0) {
        fprintf(stderr, "[DLMS] cannot open register pool; exiting\n");
        return 1;
    }

    dlc_init();
    fprintf(stderr, "[DLMS] poller started\n");

    /* Tick fairly often; dlc_poll_all() rate-limits itself to the configured
     * poll interval and backs off after a failed connect. */
    const struct timespec tick = { .tv_sec = 0, .tv_nsec = 250 * 1000 * 1000 };
    while (!g_stop) {
        dlc_poll_all();
        nanosleep(&tick, NULL);
    }

    dlc_deinit();
    fprintf(stderr, "[DLMS] poller stopped\n");
    return 0;
}
