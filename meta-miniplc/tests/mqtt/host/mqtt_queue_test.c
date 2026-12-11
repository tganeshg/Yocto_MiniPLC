/* The 1024-message queue (design 03 §7.3) on its own. */
#include "check.h"
#include "mqtt_queue.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static mqq_t q;

static void push(int n)
{
    char p[32];
    snprintf(p, sizeof(p), "m%d", n);
    mqq_push(&q, "t", p, strlen(p));
}

/* Payload number of the i-th oldest message. */
static int nth(uint32_t i)
{
    return atoi(q.slot[(q.head + i) % MQQ_CAP].payload + 1);
}

int main(void)
{
    mqq_init(&q);
    CHECK(mqq_next(&q) == NULL && q.count == 0, "empty");
    for (int i = 0; i < 5; i++) push(i);
    mqq_msg_t *m = mqq_next(&q);
    CHECK(m && !strcmp(m->payload, "m0") && m->len == 2, "oldest first");
    mqq_sent(&q, m, 100);
    m = mqq_next(&q);
    CHECK(m && !strcmp(m->payload, "m1"), "next waiting skips the one in flight");
    mqq_sent(&q, m, 101);
    CHECK(q.in_flight == 2 && q.count == 5, "two in flight, five held");
    CHECK(!mqq_ack(&q, 999), "unknown id: nothing removed");
    CHECK(mqq_ack(&q, 101) && q.count == 4 && q.in_flight == 1, "ack out of order removes that one");
    CHECK(nth(0) == 0 && nth(1) == 2 && nth(3) == 4, "order kept after removing from the middle");
    CHECK(mqq_ack(&q, 100) && q.count == 3 && q.acked == 2, "ack the oldest");
    CHECK(!mqq_ack(&q, 100), "a second ack of the same id does nothing");

    /* link lost: in flight goes back to waiting, oldest still first */
    m = mqq_next(&q); mqq_sent(&q, m, 200);
    m = mqq_next(&q); mqq_sent(&q, m, 201);
    mqq_requeue(&q);
    CHECK(q.in_flight == 0, "requeue: none in flight");
    m = mqq_next(&q);
    CHECK(m && !strcmp(m->payload, "m2"), "requeue: resent from the oldest");
    CHECK(!mqq_ack(&q, 200), "ack for an id from before the drop is ignored");

    /* full: the oldest is dropped and counted, also when in flight */
    mqq_free(&q);
    mqq_init(&q);
    for (int i = 0; i < MQQ_CAP; i++) push(i);
    CHECK(q.count == MQQ_CAP && q.dropped == 0, "1024 fit");
    m = mqq_next(&q); mqq_sent(&q, m, 7);          /* m0 in flight */
    char p[8] = "x";
    CHECK(mqq_push(&q, "t", p, 1) == 1, "1025th: oldest dropped (returns 1)");
    CHECK(q.count == MQQ_CAP && q.dropped == 1 && q.in_flight == 0 && nth(0) == 1, "m0 (in flight) dropped, m1 is oldest");
    CHECK(!mqq_ack(&q, 7), "late ack of the dropped message is ignored");
    for (int i = 0; i < 3000; i++) push(10000 + i);
    CHECK(q.count == MQQ_CAP && q.dropped == 3001, "keeps the newest 1024, counts every drop (%llu)", (unsigned long long)q.dropped);
    CHECK(nth(0) == 10000 + 3000 - MQQ_CAP && nth(MQQ_CAP - 1) == 12999, "oldest and newest after wrapping");
    int ordered = 1;
    for (uint32_t i = 1; i < q.count; i++) ordered &= nth(i) == nth(i - 1) + 1;
    CHECK(ordered, "still in order after wrapping");

    /* drain the whole ring with a window of 10, acks in mixed order */
    uint32_t sent = 0;
    int mid = 1000, expect = nth(0), inorder = 1;
    while (q.count) {
        int mids[10], n = 0;
        while (n < 10 && (m = mqq_next(&q))) { inorder &= atoi(m->payload + 1) == expect++; mqq_sent(&q, m, mid); mids[n++] = mid++; }
        for (int k = n - 1; k >= 0; k--) sent += mqq_ack(&q, mids[k]);
    }
    CHECK(sent == MQQ_CAP && inorder && q.in_flight == 0, "drained 1024 in order with out-of-order acks (%u)", sent);
    CHECK(mqq_push(&q, "t", p, 1) == 0 && q.count == 1, "usable again after draining");

    /* large payload is copied whole */
    static char big[8193];
    memset(big, 'a', 8192);
    mqq_push(&q, "topic/x", big, 8192);
    m = &q.slot[(q.head + 1) % MQQ_CAP];
    CHECK(m->len == 8192 && m->payload[8191] == 'a' && m->payload[8192] == 0 && !strcmp(m->topic, "topic/x"), "8 kB copied");
    mqq_free(&q);
    return DONE("mqtt_queue");
}
