/*
 * GET /api/system/health --- CPU load and memory use, for the Overview gauges.
 *
 *   { cpuPct, memTotalKb, memAvailableKb, memUsedPct }
 *
 * CPU load is the busy share of /proc/stat over the last second or more (not
 * the load average, which reads about 1 on an idle RT kernel because tasks wake
 * on the tick). Samples are shared by all callers: a request less than a second
 * after the last one gets the same value, so several browsers polling do not
 * shrink the window. The first request (or one after a long pause) waits half
 * a second for a second sample.
 *
 * Memory "used" is MemTotal - MemAvailable: page cache the kernel can drop is
 * not counted as used.
 */
#include "rest_health.h"
#include "rest_util.h"

#include <civetweb.h>
#include <json-c/json.h>

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef HEALTH_STAT                       /* the test uses its own */
#define HEALTH_STAT    "/proc/stat"
#define HEALTH_MEMINFO "/proc/meminfo"
#endif

static int read_cpu(unsigned long long *busy, unsigned long long *all)
{
    unsigned long long v[8] = {0};
    FILE *f = fopen(HEALTH_STAT, "r");
    if (!f) return -1;
    int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                   &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
    fclose(f);
    if (n < 4) return -1;
    *all = 0;
    for (int i = 0; i < 8; i++) *all += v[i];
    *busy = *all - v[3] - v[4];                  /* minus idle, iowait */
    return 0;
}

static double mono_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

static pthread_mutex_t cpu_mx = PTHREAD_MUTEX_INITIALIZER;
static unsigned long long prev_busy, prev_all;
static double prev_t = -1e9;
static int last_pct = -1;

/* 0..100, or -1 if /proc/stat cannot be read. */
static int cpu_pct(void)
{
    unsigned long long b, a;
    pthread_mutex_lock(&cpu_mx);
    double now = mono_s();
    if (now - prev_t > 60.0 || last_pct < 0) {          /* no recent sample: take one */
        if (read_cpu(&prev_busy, &prev_all) == 0) {
            prev_t = now;
            pthread_mutex_unlock(&cpu_mx);
            usleep(500000);
            pthread_mutex_lock(&cpu_mx);
            now = mono_s();
        }
    }
    if (now - prev_t >= 0.5 && read_cpu(&b, &a) == 0) {
        if (a > prev_all && b >= prev_busy) {
            unsigned long long db = b - prev_busy, da = a - prev_all;
            last_pct = (int)((db * 100ULL + da / 2) / da);
            if (last_pct > 100) last_pct = 100;
        }
        if (now - prev_t >= 1.0 || last_pct < 0) {      /* keep the window at least 1 s */
            prev_busy = b;
            prev_all = a;
            prev_t = now;
        }
    }
    int r = last_pct;
    pthread_mutex_unlock(&cpu_mx);
    return r;
}

/* kB from /proc/meminfo; -1 if missing. */
static void meminfo(long long *total, long long *avail)
{
    char line[128];
    long long v;
    *total = *avail = -1;
    FILE *f = fopen(HEALTH_MEMINFO, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "MemTotal: %lld kB", &v) == 1) *total = v;
        else if (sscanf(line, "MemAvailable: %lld kB", &v) == 1) *avail = v;
    }
    fclose(f);
}

static int handle_health(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (rest_options(conn)) return 204;
    if (strcmp(mg_get_request_info(conn)->request_method, "GET") != 0) {
        rest_reply_error(conn, 405, "GET only");
        return 405;
    }
    int cpu = cpu_pct();
    long long total, avail;
    meminfo(&total, &avail);
    bool mem_ok = total > 0 && avail >= 0 && avail <= total;

    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "cpuPct", cpu >= 0 ? json_object_new_int(cpu) : NULL);
    json_object_object_add(o, "memTotalKb", mem_ok ? json_object_new_int64(total) : NULL);
    json_object_object_add(o, "memAvailableKb", mem_ok ? json_object_new_int64(avail) : NULL);
    json_object_object_add(o, "memUsedPct",
                           mem_ok ? json_object_new_int((int)(((total - avail) * 100 + total / 2) / total)) : NULL);
    rest_reply_json(conn, 200, o);
    return 200;
}

void rest_health_register(struct mg_context *ctx)
{
    mg_set_request_handler(ctx, "/api/system/health", handle_health, NULL);
}
