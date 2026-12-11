/* Data messages waiting for the broker, see mqtt_queue.h. */
#include "mqtt_queue.h"

#include <stdlib.h>
#include <string.h>

static mqq_msg_t *at(mqq_t *q, uint32_t i) { return &q->slot[(q->head + i) % MQQ_CAP]; }

static void release(mqq_msg_t *m)
{
    free(m->topic);
    free(m->payload);
    memset(m, 0, sizeof(*m));
}

void mqq_init(mqq_t *q) { memset(q, 0, sizeof(*q)); }

void mqq_free(mqq_t *q)
{
    for (uint32_t i = 0; i < q->count; i++) release(at(q, i));
    mqq_init(q);
}

/* Drop the oldest. */
static void drop_head(mqq_t *q)
{
    mqq_msg_t *m = at(q, 0);
    if (m->in_flight) q->in_flight--;
    release(m);
    q->head = (q->head + 1) % MQQ_CAP;
    q->count--;
}

int mqq_push(mqq_t *q, const char *topic, const char *payload, size_t len)
{
    char *t = strdup(topic), *p = malloc(len + 1);
    if (!t || !p) { free(t); free(p); return -1; }
    memcpy(p, payload, len);
    p[len] = '\0';
    int dropped = 0;
    if (q->count == MQQ_CAP) {
        drop_head(q);
        q->dropped++;
        dropped = 1;
    }
    mqq_msg_t *m = at(q, q->count++);
    m->topic = t;
    m->payload = p;
    m->len = len;
    m->mid = 0;
    m->in_flight = false;
    return dropped;
}

mqq_msg_t *mqq_next(mqq_t *q)
{
    for (uint32_t i = 0; i < q->count; i++)
        if (!at(q, i)->in_flight) return at(q, i);
    return NULL;
}

void mqq_sent(mqq_t *q, mqq_msg_t *m, int mid)
{
    if (!m->in_flight) q->in_flight++;
    m->in_flight = true;
    m->mid = mid;
}

bool mqq_ack(mqq_t *q, int mid)
{
    for (uint32_t i = 0; i < q->count; i++) {
        mqq_msg_t *m = at(q, i);
        if (!m->in_flight || m->mid != mid) continue;
        release(m);
        q->in_flight--;
        q->acked++;
        /* close the gap: move the older ones up by one */
        for (uint32_t k = i; k > 0; k--) *at(q, k) = *at(q, k - 1);
        memset(at(q, 0), 0, sizeof(mqq_msg_t));
        q->head = (q->head + 1) % MQQ_CAP;
        q->count--;
        return true;
    }
    return false;
}

uint32_t mqq_clear(mqq_t *q)
{
    uint32_t n = q->count;
    for (uint32_t i = 0; i < n; i++) release(at(q, i));
    q->head = 0;
    q->count = 0;
    q->in_flight = 0;
    return n;
}

void mqq_requeue(mqq_t *q)
{
    for (uint32_t i = 0; i < q->count; i++) {
        at(q, i)->in_flight = false;
        at(q, i)->mid = 0;
    }
    q->in_flight = 0;
}
