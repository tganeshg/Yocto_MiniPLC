/*
 * plc-runtime: runs the applied PLC program at a constant cycle time.
 *
 * Two processes. The supervisor owns the GPIO lines and does almost nothing. The
 * worker it forks has four threads: monitor (FIFO 85), scan (FIFO 80), exchange
 * (FIFO 10) and control (normal). If the worker dies, the supervisor sets safe
 * outputs and starts a new one; three crashes within a minute end in FAULT.
 *
 * Design: meta-miniplc/Docs/design/02-plc.md
 */
#define _GNU_SOURCE
#include "plc_runtime.h"
#include "plc_io.h"

#include <mdcu_pool.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PRIO_MONITOR  85
#define PRIO_SCAN     80
#define PRIO_EXCHANGE 10
#define CRASH_WINDOW  60           /* s */
#define CRASH_MAX     3

rt_t rt;
volatile sig_atomic_t rt_quit;
void rt_final_save(void);

static void on_signal(int s) { (void)s; rt_quit = 1; }

static const char *dir(void) { const char *d = getenv("PLC_DIR"); return d ? d : PLC_DIR; }

static int start_thread(pthread_t *t, void *(*fn)(void *), int prio, const char *name)
{
    pthread_attr_t a;
    struct sched_param sp = { .sched_priority = prio };
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 128 * 1024);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    pthread_attr_setschedparam(&a, &sp);
    int e = pthread_create(t, &a, fn, NULL);
    if (e == EPERM) {                             /* on a PC, without the rights */
        rt.realtime = false;
        pthread_attr_setinheritsched(&a, PTHREAD_INHERIT_SCHED);
        e = pthread_create(t, &a, fn, NULL);
    }
    pthread_attr_destroy(&a);
    if (e) { fprintf(stderr, "[PLC] thread %s: %s\n", name, strerror(e)); return -1; }
    pthread_setname_np(*t, name);
    return 0;
}

static bool want_run(void)
{
    char path[256], b[8] = "";
    snprintf(path, sizeof(path), "%s/state", dir());
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    (void)!read(fd, b, sizeof(b) - 1);
    close(fd);
    return !strncmp(b, "run", 3);
}

static int worker(plc_shm_t *shm, bool gpio, plc_fault_t fault)
{
    pthread_t scan, mon, ex;
    char err[160], path[256];
    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    rt.shm = shm;
    rt.gpio_ok = gpio;
    rt.start_fault = fault;
    rt.cycle_us = 10000;
    rt.realtime = mlockall(MCL_CURRENT | MCL_FUTURE) == 0;
    /* No throttling: it would stop the scan for 50 ms whenever all real-time work
     * together (interrupt threads included) takes 95 % of a second. */
    int fd = open("/proc/sys/kernel/sched_rt_runtime_us", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) { (void)!write(fd, "-1", 2); close(fd); }

    if (mdcu_pool_open() != 0) fprintf(stderr, "[PLC] register pool: %s\n", strerror(errno));
    rt_exchange_init();
    if (start_thread(&scan, rt_scan_thread, PRIO_SCAN, "plc-scan") != 0 ||
        start_thread(&ex, rt_exchange_thread, PRIO_EXCHANGE, "plc-exchange") != 0)
        return 1;
    (void)mkdir(dir(), 0755);
    snprintf(path, sizeof(path), "%s/applied.img", dir());
    if (rt_apply(path, err, sizeof(err)) != 0) fprintf(stderr, "[PLC] %s\n", err);
    else if (want_run() && !fault) {
        atomic_store(&rt.want, PLC_RUN);
        fprintf(stderr, "[PLC] program loaded, running\n");
    } else fprintf(stderr, "[PLC] program loaded, stopped\n");
    if (start_thread(&mon, rt_monitor_thread, PRIO_MONITOR, "plc-monitor") != 0) return 1;

    rt_control();
    rt_quit = 1;
    pthread_join(scan, NULL);
    pthread_join(ex, NULL);
    pthread_join(mon, NULL);
    rt_final_save();
    fprintf(stderr, "[PLC] stopped\n");
    return 0;
}

int main(void)
{
    setvbuf(stderr, NULL, _IOLBF, 0);
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGCHLD);
    sigprocmask(SIG_BLOCK, &set, &old);

    plc_shm_t *shm = plc_shm_open(true);
    if (!shm) { perror("[PLC] shared memory"); return 1; }
    bool gpio = plc_io_open() == 0;
    uint32_t last_out = 0;
    time_t crash[CRASH_MAX] = { 0 };
    plc_fault_t fault = PLC_FAULT_NONE;
    pid_t sup = getpid();

    for (;;) {
        pid_t pid = fork();
        if (pid == 0) {
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (getppid() != sup) _exit(0);
            sigprocmask(SIG_SETMASK, &old, NULL);
            int rc = worker(shm, gpio, fault);
            exit(rc);
        }
        if (pid < 0) { perror("[PLC] fork"); sleep(2); continue; }
        int st = 0, stopping = 0;
        while (waitpid(pid, &st, WNOHANG) != pid) {
            struct timespec ts = { .tv_sec = stopping ? 1 : 3600 };
            int s = sigtimedwait(&set, NULL, &ts);
            if ((s == SIGTERM || s == SIGINT) && !stopping) { stopping = 1; kill(pid, SIGTERM); }
            else if (stopping && s < 0 && errno == EAGAIN && ++stopping > 5) kill(pid, SIGKILL);
        }
        /* outputs, whatever happened to the worker */
        plc_status_t ps;
        if (plc_shm_status(shm, &ps)) last_out = ps.dout;
        else last_out = shm->st.dout;
        if (gpio) (void)plc_io_write(last_out & atomic_load(&shm->safe_hold));
        if (stopping) return 0;

        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        memmove(&crash[0], &crash[1], sizeof(crash) - sizeof(crash[0]));
        crash[CRASH_MAX - 1] = now.tv_sec;
        shm->st.crashes++;
        if (WIFEXITED(st) && WEXITSTATUS(st) == EXIT_WATCHDOG) fault = PLC_FAULT_WATCHDOG;
        else if (crash[0] && now.tv_sec - crash[0] < CRASH_WINDOW) fault = PLC_FAULT_CRASH;
        else fault = PLC_FAULT_NONE;
        fprintf(stderr, "[PLC] worker ended (%s %d), outputs safe, starting again%s\n",
                WIFSIGNALED(st) ? "signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st),
                fault ? " in FAULT" : "");
        struct timespec ts = { .tv_nsec = 200000000 };
        sigset_t stop;
        sigemptyset(&stop);
        sigaddset(&stop, SIGTERM);
        sigaddset(&stop, SIGINT);
        if (sigtimedwait(&stop, NULL, &ts) > 0) return 0;
    }
}
