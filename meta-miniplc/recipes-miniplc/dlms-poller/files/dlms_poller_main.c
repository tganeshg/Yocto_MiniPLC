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
 * Two processes: a supervisor (the pid in the pidfile, no meter or pool I/O)
 * and the worker it forks, which does the polling. If the worker dies the
 * supervisor starts a new one. Readers don't rely on that: they also treat the
 * link as down when the worker stops refreshing MDCU_SYS_DLM_ALIVE_SEC.
 *
 * Config changes: the firmware rewrites the JSON and restarts this service, so
 * there is no live-reload path here; a fresh start reloads the file.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <mdcu_pool.h>

#include "dlms_master.h"

#define RESPAWN_MIN_SEC   2     /* pause before restarting a dead worker ... */
#define RESPAWN_MAX_SEC   30    /* ... doubling up to this while it keeps dying */
#define RESPAWN_OK_SEC    60    /* a run this long resets the pause */
#define STOP_GRACE_SEC    4     /* SIGTERM -> SIGKILL */

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) { (void)sig; g_stop = 1; }

static int worker_main(void)
{
    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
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
        dlc_heartbeat();
        dlc_poll_all();
        nanosleep(&tick, NULL);
    }

    dlc_deinit();
    fprintf(stderr, "[DLMS] poller stopped\n");
    return 0;
}

/* Wait up to `sec` for one of the (blocked) signals in `set`.
 * Returns the signal, or 0 on timeout. */
static int wait_signal(const sigset_t *set, int sec)
{
    struct timespec ts = { .tv_sec = sec, .tv_nsec = 0 };
    for (;;) {
        int s = sigtimedwait(set, NULL, &ts);
        if (s > 0) return s;
        if (errno != EINTR) return 0;
    }
}

static int reap(pid_t pid, int *st)
{
    return waitpid(pid, st, WNOHANG) == pid;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* Block first, so a signal can't slip in between checks; the supervisor
     * only ever receives them through sigtimedwait(). */
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGCHLD);
    sigprocmask(SIG_BLOCK, &set, &old);

    /* For the restart pause: a leftover SIGCHLD must not cut it short. */
    sigset_t stop_set;
    sigemptyset(&stop_set);
    sigaddset(&stop_set, SIGTERM);
    sigaddset(&stop_set, SIGINT);

    pid_t supervisor = getpid();
    int pause_s = RESPAWN_MIN_SEC;

    for (;;) {
        time_t t0;
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        t0 = ts.tv_sec;

        pid_t pid = fork();
        if (pid < 0) {
            perror("[DLMS] fork");
            if (wait_signal(&stop_set, RESPAWN_MAX_SEC)) return 0;
            continue;
        }
        if (pid == 0) {
            /* Never outlive the supervisor. */
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() != supervisor) _exit(0);
            /* Handlers are installed in worker_main(); default action until
             * then is to terminate, which is what we want. */
            sigprocmask(SIG_SETMASK, &old, NULL);
            exit(worker_main());
        }

        int st = 0, stopping = 0;
        while (!reap(pid, &st)) {
            int s = wait_signal(&set, stopping ? 1 : 3600);
            if ((s == SIGTERM || s == SIGINT) && !stopping) {
                stopping = 1;
                kill(pid, SIGTERM);
            } else if (stopping && s == 0 && ++stopping > STOP_GRACE_SEC) {
                kill(pid, SIGKILL);
            }
        }
        if (stopping)
            return 0;

        clock_gettime(CLOCK_MONOTONIC, &ts);
        if (ts.tv_sec - t0 >= RESPAWN_OK_SEC)
            pause_s = RESPAWN_MIN_SEC;
        if (WIFSIGNALED(st))
            fprintf(stderr, "[DLMS] worker %d killed by signal %d; restarting in %d s\n",
                    (int)pid, WTERMSIG(st), pause_s);
        else
            fprintf(stderr, "[DLMS] worker %d exited with %d; restarting in %d s\n",
                    (int)pid, WEXITSTATUS(st), pause_s);

        if (wait_signal(&stop_set, pause_s))
            return 0;
        pause_s = pause_s * 2 > RESPAWN_MAX_SEC ? RESPAWN_MAX_SEC : pause_s * 2;
    }
}
