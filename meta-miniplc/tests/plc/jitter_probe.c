/*
 * Measures how constant a PLC-like cycle is. Run by run_jitter_test.py.
 *
 *   jitter_probe <cycle_us> <seconds> <priority> <work>
 *
 * priority 0 = normal process, else SCHED_FIFO. "work" = loop count of a fixed
 * piece of arithmetic (the same every cycle), standing in for a PLC program.
 * Prints one JSON object.
 */
#define _GNU_SOURCE
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

static int64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static int cmp(const void *a, const void *b)
{
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return (x > y) - (x < y);
}

static int32_t pct(const int32_t *v, long n, double p)
{
    return v[(long)((double)(n - 1) * p)];
}

int main(int argc, char **argv)
{
    if (argc != 5)
        return 64;
    int64_t cycle = atoll(argv[1]) * 1000;
    long n = (long)(atoll(argv[2]) * 1000000000 / cycle);
    int prio = atoi(argv[3]);
    long work = atol(argv[4]);

    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
        perror("mlockall");
    if (prio) {
        struct sched_param p = {.sched_priority = prio};
        if (sched_setscheduler(0, SCHED_FIFO, &p) != 0) {
            perror("sched_setscheduler");
            return 1;
        }
    }
    int32_t *late = malloc((size_t)n * sizeof *late), *exec = malloc((size_t)n * sizeof *exec);
    if (!late || !exec)
        return 1;
    memset(late, 0, (size_t)n * sizeof *late);      /* touch the pages now */
    memset(exec, 0, (size_t)n * sizeof *exec);

    long missed = 0, over_1ms = 0;
    volatile uint32_t sink = 1;
    int64_t due = now_ns() + cycle, first = due, last = due;
    for (long i = 0; i < n; i++) {
        struct timespec t = {due / 1000000000, due % 1000000000};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL);
        int64_t start = now_ns();
        for (long k = 0; k < work; k++)
            sink = sink * 1103515245u + 12345u;
        int64_t end = now_ns();
        late[i] = (int32_t)((start - due) / 1000);
        exec[i] = (int32_t)((end - start) / 1000);
        over_1ms += late[i] > 1000;
        last = start;
        due += cycle;
        while (end > due) {                         /* this cycle has no time left */
            missed++;
            due += cycle;
        }
    }
    /* sorting takes up to 30 ms: not at the priority of the PLC */
    struct sched_param normal = {.sched_priority = 0};
    sched_setscheduler(0, SCHED_OTHER, &normal);
    double avg = (double)(last - first) / 1000.0 / (double)(n - 1 + missed);
    qsort(late, (size_t)n, sizeof *late, cmp);
    qsort(exec, (size_t)n, sizeof *exec, cmp);
    printf("{\"cycles\":%ld,\"missed\":%ld,\"over1ms\":%ld,\"avg_cycle_us\":%.2f,"
           "\"late\":{\"median\":%d,\"p99\":%d,\"p999\":%d,\"max\":%d},"
           "\"exec\":{\"median\":%d,\"p999\":%d,\"max\":%d}}\n",
           n, missed, over_1ms, avg, pct(late, n, .5), pct(late, n, .99), pct(late, n, .999),
           late[n - 1], pct(exec, n, .5), pct(exec, n, .999), exec[n - 1]);
    return 0;
}
