/**
 * @file driver_main.c
 * Supervisor + worker for a protocol driver, see driver_main.h.
 *
 * Two processes: a supervisor (the pid in the pidfile, no device or pool I/O)
 * and the worker it forks, which does the polling. If the worker dies the
 * supervisor starts a new one. Readers don't rely on that: they also treat the
 * link as down when the worker stops refreshing its liveness stamp.
 *
 * Config changes: the firmware rewrites the JSON and restarts the service, so
 * there is no live reload; a fresh start reads the new file.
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

#include "driver_main.h"

#define RESPAWN_MIN_SEC   2     /* pause before restarting a dead worker ... */
#define RESPAWN_MAX_SEC   30    /* ... doubling up to this while it keeps dying */
#define RESPAWN_OK_SEC    60    /* a run this long resets the pause */
#define STOP_GRACE_SEC    4     /* SIGTERM -> SIGKILL */

volatile sig_atomic_t driver_stop = 0;

static void on_signal(int sig) { (void)sig; driver_stop = 1; }

static int worker_main(const driver_t *drv)
{
    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (mdcu_pool_open() != 0) {
        fprintf(stderr, "[%s] cannot open register pool: %s\n", drv->name, strerror(errno));
        return 1;
    }

    drv->init();
    fprintf(stderr, "[%s] poller started\n", drv->name);

    unsigned ms = drv->tick_ms ? drv->tick_ms : 250;
    const struct timespec tick = { .tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000 * 1000 };
    while (!driver_stop) {
        drv->tick();
        nanosleep(&tick, NULL);
    }

    drv->deinit();
    fprintf(stderr, "[%s] poller stopped\n", drv->name);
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

int driver_main(const driver_t *drv)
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
            fprintf(stderr, "[%s] fork: %s\n", drv->name, strerror(errno));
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
            exit(worker_main(drv));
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
            fprintf(stderr, "[%s] worker %d killed by signal %d; restarting in %d s\n",
                    drv->name, (int)pid, WTERMSIG(st), pause_s);
        else
            fprintf(stderr, "[%s] worker %d exited with %d; restarting in %d s\n",
                    drv->name, (int)pid, WEXITSTATUS(st), pause_s);

        if (wait_signal(&stop_set, pause_s))
            return 0;
        pause_s = pause_s * 2 > RESPAWN_MAX_SEC ? RESPAWN_MAX_SEC : pause_s * 2;
    }
}
