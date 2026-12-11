/*
 * mqtt_link.h --- the connection to the broker (design 03 §4, §7).
 *
 * libmosquitto runs on its own network thread, so DNS, connect timeouts and a
 * dead broker never hold up rule sampling. Connect sets the last will
 * (<base>/status {"online":false}, retained); every (re)connect publishes the
 * retained status and meta first, then the data queue oldest first. A clean
 * stop publishes "offline" itself. Reconnects back off 1, 2, 4 ... 60 s.
 * TLS: files in MQC_TLS_DIR (CA, client certificate and key); failures are
 * reported in words ("broker certificate not trusted: check the CA").
 *
 * One link per process; all calls are thread safe.
 */
#ifndef MQTT_LINK_H
#define MQTT_LINK_H

#include "mqtt_config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MQTT_PUBLISHER_VERSION "0.9.0"

#define MQL_MAX_PAYLOAD   8192     /* bigger data messages are not sent (§7.3) */
#define MQL_PER_PUMP      2        /* pump every 100 ms -> at most 20 messages/s */
#define MQL_WINDOW        10       /* data messages in flight at once */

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

int  mql_start(const mqc_config_t *c, const char *client_id, const char *base_topic);
void mql_stop(void);
/* Queue a data message. Returns 1 if the oldest was dropped, 0, -1 too big or out of memory. */
int  mql_push(const char *topic, const char *payload, size_t len);
/* Retained meta (<base>/meta): sent now if connected, and on every connect. */
void mql_set_meta(const char *json);
/* From the main loop: hand waiting messages to the library. */
void mql_pump(void);
void mql_status(mql_status_t *out);
const char *mql_err_name(mql_err_t e);

#endif
