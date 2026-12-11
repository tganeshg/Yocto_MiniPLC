/*
 * mqtt_queue.h --- data messages waiting for the broker (design 03 §7.3).
 *
 * A ring of MQQ_CAP messages, oldest first. A message is WAITING until it is
 * handed to the MQTT library, then IN FLIGHT until the broker acknowledges it
 * (QoS 1; for QoS 0 the library reports it as sent). Only then is it removed.
 * When the link drops, messages in flight go back to WAITING and are sent again
 * (QoS 1 allows a repeat, never a loss). When the ring is full the oldest
 * message is dropped and counted, also if it is in flight.
 *
 * No locking and no I/O: the publisher holds its own mutex around every call.
 */
#ifndef MQTT_QUEUE_H
#define MQTT_QUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MQQ_CAP 1024

typedef struct {
    char    *topic;
    char    *payload;
    size_t   len;
    int      mid;            /* library message id while in flight */
    bool     in_flight;
} mqq_msg_t;

typedef struct {
    mqq_msg_t slot[MQQ_CAP];
    uint32_t  head;          /* oldest */
    uint32_t  count;
    uint32_t  in_flight;
    uint64_t  dropped;       /* overwritten because the ring was full */
    uint64_t  acked;         /* removed after the broker acknowledged */
} mqq_t;

void mqq_init(mqq_t *q);
void mqq_free(mqq_t *q);
/* Copy a message in. Returns 1 if the oldest had to be dropped, 0, or -1 out of memory. */
int mqq_push(mqq_t *q, const char *topic, const char *payload, size_t len);
/* Oldest WAITING message, or NULL. */
mqq_msg_t *mqq_next(mqq_t *q);
void mqq_sent(mqq_t *q, mqq_msg_t *m, int mid);
/* Acknowledged: remove it. False if no message has this id (e.g. dropped meanwhile). */
bool mqq_ack(mqq_t *q, int mid);
/* Link lost: everything in flight is WAITING again. */
void mqq_requeue(mqq_t *q);
/* Drop everything (sent or not); returns how many. Counters are kept. */
uint32_t mqq_clear(mqq_t *q);

#endif
