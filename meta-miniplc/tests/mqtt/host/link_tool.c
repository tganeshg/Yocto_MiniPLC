/*
 * The broker link and queue on their own (design 03 step 3), driven from stdin
 * by outage_test.py. A thread pumps every 100 ms, like the publisher's tick.
 *
 *   link_tool HOST PORT BASE      prints "ok ready"
 *   push N      queue N data messages {"n":k}, k counting from 1, to BASE/data/t
 *   status      one line: connected buffered sent dropped connects err
 *   quit        clean stop (publishes offline), prints "ok"
 */
#include "mqtt_link.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static atomic_bool stop;

static void *pump(void *a)
{
    (void)a;
    struct timespec t = { 0, 100 * 1000000L };
    while (!atomic_load(&stop)) {
        mql_pump();
        nanosleep(&t, NULL);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: link_tool HOST PORT BASE [KEEPALIVE]\n"); return 2; }
    mqc_config_t c;
    mqc_defaults(&c);
    c.enabled = true;
    snprintf(c.host, sizeof(c.host), "%s", argv[1]);
    c.port = atoi(argv[2]);
    if (argc > 4) c.keepalive_s = (uint16_t)atoi(argv[4]);
    char topic[MQC_TOPIC_LEN + 16];
    snprintf(topic, sizeof(topic), "%s/data/t", argv[3]);
    if (mql_start(&c, "fxlink", argv[3]) != 0) { puts("error start"); return 1; }
    mql_set_meta("{\"meta\":1}");
    pthread_t th;
    pthread_create(&th, NULL, pump, NULL);
    setvbuf(stdout, NULL, _IOLBF, 0);
    puts("ok ready");

    char line[128];
    long n = 0;
    while (fgets(line, sizeof(line), stdin)) {
        if (!strncmp(line, "push ", 5)) {
            long k = atol(line + 5);
            for (long i = 0; i < k; i++) {
                char p[32];
                int len = snprintf(p, sizeof(p), "{\"n\":%ld}", ++n);
                mql_push(topic, p, (size_t)len);
            }
            puts("ok");
        } else if (!strncmp(line, "status", 6)) {
            mql_status_t s;
            mql_status(&s);
            printf("%d %u %llu %llu %llu %s\n", s.connected, s.buffered, (unsigned long long)s.sent,
                   (unsigned long long)s.dropped, (unsigned long long)s.connects, s.err ? mql_err_name(s.err) : "-");
        } else if (!strncmp(line, "quit", 4)) {
            break;
        } else {
            puts("error unknown command");
        }
    }
    atomic_store(&stop, true);
    pthread_join(th, NULL);
    mql_stop();
    puts("ok");
    return 0;
}
