/* The connection to the broker, see mqtt_link.h. */
#define _GNU_SOURCE
#include "mqtt_link.h"
#include "mqtt_queue.h"

#include <mosquitto.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static struct {
    pthread_mutex_t mx;               /* recursive: callbacks may run inside a library call */
    pthread_cond_t  cv;
    pthread_t       thread;
    bool            running, stop;
    struct mosquitto *m;
    char            host[MQC_HOST_LEN];
    int             port, keepalive, qos;
    char            status_topic[MQC_TOPIC_LEN + 16], meta_topic[MQC_TOPIC_LEN + 16];
    char           *meta;
    mqq_t           q;
    mql_status_t    st;
    int             offline_mid;      /* the clean-stop "offline" message */
    bool            offline_acked;
    int             backoff_s;
} L;

static int64_t wall_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

const char *mql_err_name(mql_err_t e)
{
    static const char *const n[] = { "", "dns", "refused", "auth", "tls", "timeout", "lost", "protocol", "other" };
    return (unsigned)e < sizeof(n) / sizeof(n[0]) ? n[e] : "other";
}

static void set_err(mql_err_t e, const char *text)
{
    L.st.err = e;
    snprintf(L.st.err_text, sizeof(L.st.err_text), "%s", text);
}

/* A failed connect or a dropped link, from a libmosquitto result. */
static void set_err_rc(int rc)
{
    if (rc == MOSQ_ERR_EAI) set_err(MQL_E_DNS, "host name not found");
    else if (rc == MOSQ_ERR_ERRNO && errno == ECONNREFUSED) set_err(MQL_E_REFUSED, "connection refused");
    else if (rc == MOSQ_ERR_ERRNO && (errno == ETIMEDOUT || errno == EHOSTUNREACH || errno == ENETUNREACH))
        set_err(MQL_E_TIMEOUT, strerror(errno));
    else if (rc == MOSQ_ERR_TLS || rc == MOSQ_ERR_TLS_HANDSHAKE) set_err(MQL_E_TLS, mosquitto_strerror(rc));
    else if (rc == MOSQ_ERR_PROTOCOL) set_err(MQL_E_PROTOCOL, mosquitto_strerror(rc));
    else if (rc == MOSQ_ERR_CONN_LOST || rc == MOSQ_ERR_NO_CONN || rc == MOSQ_ERR_KEEPALIVE)
        set_err(MQL_E_LOST, mosquitto_strerror(rc));
    else if (rc == MOSQ_ERR_ERRNO) set_err(MQL_E_OTHER, strerror(errno));
    else set_err(MQL_E_OTHER, mosquitto_strerror(rc));
}

static void publish_retained(const char *topic, const char *payload, int *mid)
{
    int rc = mosquitto_publish(L.m, mid, topic, (int)strlen(payload), payload, 1, true);
    if (rc != MOSQ_ERR_SUCCESS)
        fprintf(stderr, "[MQTT] cannot publish %s: %s\n", topic, mosquitto_strerror(rc));
}

static void on_connect(struct mosquitto *m, void *ud, int rc)
{
    (void)m; (void)ud;
    pthread_mutex_lock(&L.mx);
    if (rc == 0) {
        char st[160];
        L.st.connected = true;
        L.st.connects++;
        L.backoff_s = 1;
        set_err(MQL_E_NONE, "");
        snprintf(st, sizeof(st), "{\"online\":true,\"fw\":\"%s\",\"ts\":%lld}", MQTT_PUBLISHER_VERSION, (long long)wall_ms());
        publish_retained(L.status_topic, st, NULL);
        if (L.meta) publish_retained(L.meta_topic, L.meta, NULL);
        fprintf(stderr, "[MQTT] connected to %s:%d, %u messages waiting\n", L.host, L.port, L.q.count);
    } else {
        set_err(rc == 4 || rc == 5 ? MQL_E_AUTH : MQL_E_REFUSED, mosquitto_connack_string(rc));
        fprintf(stderr, "[MQTT] broker refused the connection: %s\n", mosquitto_connack_string(rc));
    }
    pthread_mutex_unlock(&L.mx);
}

static void on_publish(struct mosquitto *m, void *ud, int mid)
{
    (void)m; (void)ud;
    pthread_mutex_lock(&L.mx);
    if (mqq_ack(&L.q, mid)) {
        L.st.sent++;
        L.st.last_ok_ms = wall_ms();
    } else if (mid == L.offline_mid && mid) {
        L.offline_acked = true;
        pthread_cond_broadcast(&L.cv);
    }
    pthread_mutex_unlock(&L.mx);
}

/* Sleep for the backoff, or until stopped. Doubles it up to 60 s. */
static void backoff_wait(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += L.backoff_s;
    while (!L.stop && pthread_cond_timedwait(&L.cv, &L.mx, &t) == 0) {}
    L.backoff_s = L.backoff_s * 2 > 60 ? 60 : L.backoff_s * 2;
}

static void *net_thread(void *arg)
{
    (void)arg;
    bool first = true;
    pthread_mutex_lock(&L.mx);
    while (!L.stop) {
        pthread_mutex_unlock(&L.mx);
        /* Non-blocking TCP connect: a host that never answers times out after the
         * keep-alive in the loop below, and a stop is seen within 200 ms. Only the
         * name lookup still blocks (mql_stop does not wait for it). */
        int rc = first ? mosquitto_connect_async(L.m, L.host, L.port, L.keepalive) : mosquitto_reconnect_async(L.m);
        int saved = errno;
        pthread_mutex_lock(&L.mx);
        if (rc != MOSQ_ERR_SUCCESS) {
            errno = saved;
            set_err_rc(rc);
            fprintf(stderr, "[MQTT] cannot connect to %s:%d: %s; next try in %d s\n", L.host, L.port,
                    L.st.err_text, L.backoff_s);
            backoff_wait();
            continue;
        }
        first = false;
        while (!L.stop) {
            pthread_mutex_unlock(&L.mx);
            rc = mosquitto_loop(L.m, 200, 1);
            saved = errno;
            pthread_mutex_lock(&L.mx);
            if (rc != MOSQ_ERR_SUCCESS) break;
        }
        bool was = L.st.connected;
        L.st.connected = false;
        mqq_requeue(&L.q);
        if (L.stop) break;
        if (L.st.err == MQL_E_NONE || was) {
            errno = saved;
            if (!was && rc == MOSQ_ERR_KEEPALIVE) set_err(MQL_E_TIMEOUT, "no answer from the broker");
            else set_err_rc(rc);
        }
        fprintf(stderr, "[MQTT] %s %s:%d%s: %s; next try in %d s\n", was ? "link to" : "cannot connect to", L.host, L.port,
                was ? " down" : "", L.st.err_text, L.backoff_s);
        backoff_wait();
    }
    pthread_mutex_unlock(&L.mx);
    return NULL;
}

int mql_start(const mqc_config_t *c, const char *client_id, const char *base_topic)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&L.mx, &a);
    pthread_cond_init(&L.cv, NULL);
    mqq_init(&L.q);
    snprintf(L.host, sizeof(L.host), "%s", c->host);
    L.port = c->port;
    L.keepalive = c->keepalive_s;
    L.qos = c->qos;
    L.backoff_s = 1;
    snprintf(L.status_topic, sizeof(L.status_topic), "%s/status", base_topic);
    snprintf(L.meta_topic, sizeof(L.meta_topic), "%s/meta", base_topic);

    mosquitto_lib_init();
    L.m = mosquitto_new(client_id, true, NULL);
    if (!L.m) { fprintf(stderr, "[MQTT] out of memory\n"); return -1; }
    mosquitto_threaded_set(L.m, true);
    mosquitto_connect_callback_set(L.m, on_connect);
    mosquitto_publish_callback_set(L.m, on_publish);
    const char *offline = "{\"online\":false}";
    mosquitto_will_set(L.m, L.status_topic, (int)strlen(offline), offline, 1, true);
    if (c->username[0]) mosquitto_username_pw_set(L.m, c->username, c->password_set ? c->password : NULL);
    if (c->tls) fprintf(stderr, "[MQTT] TLS is not built yet (design 03 step 8); connecting without it\n");

    L.running = pthread_create(&L.thread, NULL, net_thread, NULL) == 0;
    return L.running ? 0 : -1;
}

void mql_stop(void)
{
    if (!L.m) return;
    pthread_mutex_lock(&L.mx);
    if (L.st.connected) {                       /* tell subscribers ourselves */
        publish_retained(L.status_topic, "{\"online\":false}", &L.offline_mid);
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_sec += 2;
        while (!L.offline_acked && pthread_cond_timedwait(&L.cv, &L.mx, &t) == 0) {}
        mosquitto_disconnect(L.m);
    }
    L.stop = true;
    pthread_cond_broadcast(&L.cv);
    pthread_mutex_unlock(&L.mx);
    if (L.running) {
        /* The thread leaves within 200 ms, unless it is stuck in a name lookup:
         * then leave it, the process is ending anyway. */
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_sec += 2;
        if (pthread_timedjoin_np(L.thread, NULL, &t) != 0) {
            fprintf(stderr, "[MQTT] network thread busy (name lookup?); not waiting for it\n");
            return;
        }
    }
    mosquitto_destroy(L.m);
    mosquitto_lib_cleanup();
    L.m = NULL;
    mqq_free(&L.q);
    free(L.meta);
    L.meta = NULL;
}

int mql_push(const char *topic, const char *payload, size_t len)
{
    pthread_mutex_lock(&L.mx);
    int rc;
    if (len > MQL_MAX_PAYLOAD) {
        L.st.too_big++;
        rc = -1;
    } else {
        rc = mqq_push(&L.q, topic, payload, len);
        if (rc == 1) L.st.dropped++;
    }
    pthread_mutex_unlock(&L.mx);
    return rc;
}

void mql_set_meta(const char *json)
{
    pthread_mutex_lock(&L.mx);
    free(L.meta);
    L.meta = strdup(json);
    if (L.st.connected && L.meta) publish_retained(L.meta_topic, L.meta, NULL);
    pthread_mutex_unlock(&L.mx);
}

void mql_pump(void)
{
    pthread_mutex_lock(&L.mx);
    for (int i = 0; i < MQL_PER_PUMP && L.st.connected && L.q.in_flight < MQL_WINDOW; i++) {
        mqq_msg_t *msg = mqq_next(&L.q);
        if (!msg) break;
        int mid = 0;
        int rc = mosquitto_publish(L.m, &mid, msg->topic, (int)msg->len, msg->payload, L.qos, false);
        if (rc != MOSQ_ERR_SUCCESS) break;          /* link going down; the loop thread notices */
        mqq_sent(&L.q, msg, mid);
    }
    pthread_mutex_unlock(&L.mx);
}

void mql_status(mql_status_t *out)
{
    pthread_mutex_lock(&L.mx);
    *out = L.st;
    out->buffered = L.q.count;
    pthread_mutex_unlock(&L.mx);
}
