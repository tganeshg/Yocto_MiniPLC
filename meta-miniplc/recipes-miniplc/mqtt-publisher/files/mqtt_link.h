/*
 * mqtt_link.h --- one connection to the broker (design 03 §4, §7; design 04 §4).
 *
 * JSON and Sparkplug B each run as their own process with one link: own broker,
 * client id, last will, 1024 ring buffer, reconnect backoff and status, so a
 * problem or a restart of one does not touch the other.
 *
 * libmosquitto runs on the link's own network thread, so DNS, connect timeouts
 * and a dead broker never hold up rule sampling. After every (re)connect the link
 * holds its data queue back until the owner has sent what must come first (JSON:
 * retained status and meta; Sparkplug: the births) and calls mql_release(); then
 * the queue goes out oldest first. A clean stop sends the owner's last message
 * itself (JSON "offline", Sparkplug NDEATH). Reconnects back off 1, 2, 4 ... 60 s.
 * TLS: files from mqc_tls_path() (CA, client certificate and key); failures are
 * reported in words ("broker certificate not trusted: check the CA").
 *
 * All calls are thread safe. Callbacks (on_message) run on the network thread
 * and must only hand the message over (copy it, set a flag), never call back
 * into the publisher's own locks.
 */
#ifndef MQTT_LINK_H
#define MQTT_LINK_H

#include "mqtt_config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MQTT_PUBLISHER_VERSION "0.11.0"

#define MQL_MAX_PAYLOAD   8192     /* bigger data messages are not sent (§7.3) */
#define MQL_PER_PUMP      2        /* pump every 100 ms -> at most 20 messages/s */
#define MQL_WINDOW        10       /* data messages in flight at once */
#define MQL_MAX_SUBS      4

typedef enum {
    MQL_E_NONE = 0, MQL_E_DNS, MQL_E_REFUSED, MQL_E_AUTH, MQL_E_TLS, MQL_E_TIMEOUT,
    MQL_E_LOST, MQL_E_PROTOCOL, MQL_E_OTHER
} mql_err_t;

typedef struct {
    bool      connected;
    mql_err_t err;              /* why the last attempt failed or the link dropped */
    char      err_text[160];
    uint32_t  buffered;         /* data messages not yet acknowledged */
    uint64_t  sent;             /* data messages acknowledged */
    uint64_t  dropped;          /* overwritten because the queue was full */
    uint64_t  too_big;          /* over MQL_MAX_PAYLOAD, not sent */
    uint64_t  connects;
    int64_t   last_ok_ms;       /* wall clock of the last acknowledged data message, 0 = none */
} mql_status_t;

typedef struct mql mql_t;

typedef struct {
    const char *name;           /* log prefix, e.g. "MQTT", "SPB" */
    const char *client_id;
    int         qos;            /* data messages: 0 or 1 */
    /* last will, sent by the broker if the link dies */
    const char *will_topic;
    const void *will;
    size_t      will_len;
    int         will_qos;
    bool        will_retain;
    /* subscribed on every connect */
    const char *subs[MQL_MAX_SUBS];
    int         n_subs;
    void      (*on_message)(void *ud, const char *topic, const void *payload, size_t len);
    /* called by mql_pump() for each data message just before it is handed to the
     * library: return a malloc'd replacement (*out_len set) or NULL to send as is */
    char     *(*on_send)(void *ud, const char *payload, size_t len, size_t *out_len);
    /* called on the network thread before every connect attempt, e.g. to set a
     * new will with mql_set_will() (Sparkplug: NDEATH with the next bdSeq) */
    void      (*before_connect)(void *ud, mql_t *l);
    void       *ud;
    int         stagger_ms;     /* added to every reconnect wait (the two services do not retry together) */
} mql_opts_t;

/* Starts the network thread. NULL if out of memory. */
mql_t *mql_start(const mqc_config_t *c, const mql_opts_t *o);
/* From before_connect only. */
void   mql_set_will(mql_t *l, const char *topic, const void *payload, size_t len, int qos, bool retain);
/* Drop the queue (sent or not), counted as dropped. Returns how many. */
uint32_t mql_clear(mql_t *l);
/* Close the connection; the network thread connects again after the backoff. */
void   mql_reconnect(mql_t *l);
/* Clean stop: if connected, send last (QoS 1, waited for up to 2 s), disconnect, free. */
void   mql_stop(mql_t *l, const char *last_topic, const void *last, size_t last_len, bool last_retain);

/* Queue a data message. Returns 1 if the oldest was dropped, 0, -1 too big or out of memory. */
int    mql_push(mql_t *l, const char *topic, const void *payload, size_t len);
/* Publish now, outside the queue (status, meta, births). -1 if not connected. */
int    mql_publish(mql_t *l, const char *topic, const void *payload, size_t len, int qos, bool retain);
/* True once after each new connection; the queue stays held until mql_release(). */
bool   mql_take_connect(mql_t *l);
void   mql_release(mql_t *l);
/* From the main loop: hand waiting messages to the library. */
void   mql_pump(mql_t *l);
void   mql_status(mql_t *l, mql_status_t *out);
const char *mql_err_name(mql_err_t e);

#endif
