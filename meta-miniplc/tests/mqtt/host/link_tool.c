/*
 * The broker link and queue on their own (design 03 step 3, design 04 step 1),
 * driven from stdin by outage_test.py and links_test.py. A thread pumps every
 * 100 ms, like the publisher's tick; after each connect it publishes the retained
 * status and meta, then releases the queue (as the publisher does).
 *
 *   link_tool HOST PORT BASE [KEEPALIVE [PORT2]]   prints "ok ready"
 *       PORT2: a second link (client fxlink2, base BASE2) to PORT2 on the same host
 *   push N / push2 N      queue N data messages {"n":k}, k from 1, to BASE/data/t (BASE2/...)
 *   status / status2      one line: connected buffered sent dropped connects err
 *   quit                  clean stop of both (publishes offline), prints "ok"
 */
#include "mqtt_link.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static atomic_bool stop;

typedef struct {
    mql_t *l;
    char   base[MQC_TOPIC_LEN], status[MQC_TOPIC_LEN + 16], meta[MQC_TOPIC_LEN + 16], data[MQC_TOPIC_LEN + 16];
    long   n;
} link_t;
static link_t L1, L2;

static void *pump(void *a)
{
    (void)a;
    struct timespec t = { 0, 100 * 1000000L };
    while (!atomic_load(&stop)) {
        link_t *ls[2] = { &L1, &L2 };
        for (int i = 0; i < 2; i++) {
            if (!ls[i]->l) continue;
            if (mql_take_connect(ls[i]->l)) {
                const char *on = "{\"online\":true}", *meta = "{\"meta\":1}";
                mql_publish(ls[i]->l, ls[i]->status, on, strlen(on), 1, true);
                mql_publish(ls[i]->l, ls[i]->meta, meta, strlen(meta), 1, true);
                mql_release(ls[i]->l);
            }
            mql_pump(ls[i]->l);
        }
        nanosleep(&t, NULL);
    }
    return NULL;
}

static int open_link(link_t *k, const mqc_config_t *c, const char *id, const char *base, int stagger)
{
    static const char off[] = "{\"online\":false}";
    snprintf(k->base, sizeof(k->base), "%s", base);
    snprintf(k->status, sizeof(k->status), "%s/status", base);
    snprintf(k->meta, sizeof(k->meta), "%s/meta", base);
    snprintf(k->data, sizeof(k->data), "%s/data/t", base);
    mql_opts_t o = { .name = id, .client_id = id, .qos = 1, .will_topic = k->status, .will = off,
                     .will_len = sizeof(off) - 1, .will_qos = 1, .will_retain = true, .stagger_ms = stagger };
    k->l = mql_start(c, &o);
    return k->l ? 0 : -1;
}

static void push(link_t *k, long cnt)
{
    for (long i = 0; i < cnt; i++) {
        char p[32];
        int len = snprintf(p, sizeof(p), "{\"n\":%ld}", ++k->n);
        mql_push(k->l, k->data, p, (size_t)len);
    }
}

static void status(link_t *k)
{
    mql_status_t s;
    mql_status(k->l, &s);
    printf("%d %u %llu %llu %llu %s\n", s.connected, s.buffered, (unsigned long long)s.sent,
           (unsigned long long)s.dropped, (unsigned long long)s.connects, s.err ? mql_err_name(s.err) : "-");
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: link_tool HOST PORT BASE [KEEPALIVE [PORT2]]\n"); return 2; }
    mqc_config_t c;
    mqc_defaults(&c);
    c.enabled = true;
    snprintf(c.host, sizeof(c.host), "%s", argv[1]);
    c.port = atoi(argv[2]);
    if (argc > 4) c.keepalive_s = (uint16_t)atoi(argv[4]);
    if (open_link(&L1, &c, "fxlink", argv[3], 0) != 0) { puts("error start"); return 1; }
    if (argc > 5) {
        char base2[MQC_TOPIC_LEN];
        snprintf(base2, sizeof(base2), "%s2", argv[3]);
        c.port = atoi(argv[5]);
        if (open_link(&L2, &c, "fxlink2", base2, 500) != 0) { puts("error start"); return 1; }
    }
    pthread_t th;
    pthread_create(&th, NULL, pump, NULL);
    setvbuf(stdout, NULL, _IOLBF, 0);
    puts("ok ready");

    char line[128];
    while (fgets(line, sizeof(line), stdin)) {
        if (!strncmp(line, "push2 ", 6) && L2.l) {
            push(&L2, atol(line + 6));
            puts("ok");
        } else if (!strncmp(line, "push ", 5)) {
            push(&L1, atol(line + 5));
            puts("ok");
        } else if (!strncmp(line, "status2", 7) && L2.l) {
            status(&L2);
        } else if (!strncmp(line, "status", 6)) {
            status(&L1);
        } else if (!strncmp(line, "quit", 4)) {
            break;
        } else {
            puts("error unknown command");
        }
    }
    atomic_store(&stop, true);
    pthread_join(th, NULL);
    static const char off[] = "{\"online\":false}";
    mql_stop(L1.l, L1.status, off, sizeof(off) - 1, true);
    if (L2.l) mql_stop(L2.l, L2.status, off, sizeof(off) - 1, true);
    puts("ok");
    return 0;
}
