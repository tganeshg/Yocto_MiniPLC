/* The connection to the broker, see mqtt_link.h. */
#define _GNU_SOURCE
#include "mqtt_link.h"
#include "mqtt_queue.h"

#include <mosquitto.h>
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct mql {
    pthread_mutex_t mx;               /* recursive: callbacks may run inside a library call */
    pthread_cond_t  cv;
    pthread_t       thread;
    bool            running, stop;
    struct mosquitto *m;
    char            name[16];
    char            host[MQC_HOST_LEN];
    int             port, keepalive, qos;
    mql_opts_t      o;
    char           *subs[MQL_MAX_SUBS];
    mqq_t           q;
    mql_status_t    st;
    bool            new_connect;      /* for mql_take_connect */
    bool            held;             /* queue held until mql_release */
    int             last_mid;         /* the clean-stop last message */
    bool            last_acked;
    int             backoff_s;
    bool            err_this_try;     /* on_connect already gave the reason */
    char            tls_text[160];    /* last TLS complaint of the library */
    bool            tls_bad;          /* TLS settings unusable: do not connect */
    bool            tls_on;
};

static pthread_mutex_t g_lib_mx = PTHREAD_MUTEX_INITIALIZER;
static int g_lib_users;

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

static void set_err(mql_t *l, mql_err_t e, const char *text)
{
    l->st.err = e;
    snprintf(l->st.err_text, sizeof(l->st.err_text), "%s", text);
}

/* A failed connect or a dropped link, from a libmosquitto result. */
static void set_err_rc(mql_t *l, int rc)
{
    if (rc == MOSQ_ERR_EAI) set_err(l, MQL_E_DNS, "host name not found");
    else if (rc == MOSQ_ERR_ERRNO && errno == ECONNREFUSED) set_err(l, MQL_E_REFUSED, "connection refused");
    else if (rc == MOSQ_ERR_ERRNO && (errno == ETIMEDOUT || errno == EHOSTUNREACH || errno == ENETUNREACH))
        set_err(l, MQL_E_TIMEOUT, strerror(errno));
    else if (rc == MOSQ_ERR_TLS || rc == MOSQ_ERR_TLS_HANDSHAKE) set_err(l, MQL_E_TLS, mosquitto_strerror(rc));
    else if (rc == MOSQ_ERR_PROTOCOL) set_err(l, MQL_E_PROTOCOL, mosquitto_strerror(rc));
    else if (rc == MOSQ_ERR_CONN_LOST || rc == MOSQ_ERR_NO_CONN || rc == MOSQ_ERR_KEEPALIVE)
        set_err(l, MQL_E_LOST, mosquitto_strerror(rc));
    else if (rc == MOSQ_ERR_ERRNO) set_err(l, MQL_E_OTHER, strerror(errno));
    else set_err(l, MQL_E_OTHER, mosquitto_strerror(rc));
}

/* What the library or OpenSSL said, in words a user can act on. */
static const char *tls_words(const char *raw)
{
    static const struct { const char *has, *say; } k[] = {
        { "host name verification failed", "broker certificate is not for this host name" },
        { "has expired",                   "broker certificate has expired" },
        { "not valid yet",                 "broker certificate not valid yet (is the clock set?)" },
        { "certificate verify failed",     "broker certificate not trusted: check the CA" },
        { "inconsistent",                  "client key does not match the client certificate" },
        { "key values mismatch",           "client key does not match the client certificate" },
        { "certificate required",          "the broker wants a client certificate" },
        { "handshake failure",             "TLS handshake refused by the broker" },
        { "unknown ca",                    "the broker does not trust the client certificate" },
        { "bad certificate",               "the broker refused the client certificate" },
        { "wrong version number",          "the broker port does not speak TLS" },
        { "packet length too long",        "the broker port does not speak TLS" },
        { "Unable to load CA",             "cannot read the CA file" },
        { "Unable to load client certificate", "cannot read the client certificate" },
        { "Unable to load client key",     "cannot read the client key" },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
        if (strcasestr(raw, k[i].has)) return k[i].say;
    return raw;
}

static void on_log(struct mosquitto *m, void *ud, int level, const char *str)
{
    mql_t *l = ud;
    if (!(level & (MOSQ_LOG_ERR | MOSQ_LOG_WARNING))) return;
    if (!strstr(str, "OpenSSL") && !strstr(str, "certificate") && !strstr(str, "TLS") && !strstr(str, "host name")) return;
    /* OpenSSL says only "certificate verify failed"; the session, still open while
     * the library logs, knows whether the CA or the host name was wrong. */
    char buf[sizeof(((mql_t *)0)->tls_text)];
    snprintf(buf, sizeof(buf), "%s", str);
    SSL *ssl = mosquitto_ssl_get(m);
    if (ssl && strstr(str, "certificate verify failed")) {
        long v = SSL_get_verify_result(ssl);
        if (v == X509_V_ERR_HOSTNAME_MISMATCH || v == X509_V_ERR_IP_ADDRESS_MISMATCH)
            snprintf(buf, sizeof(buf), "host name verification failed (%s)", X509_verify_cert_error_string(v));
        else if (v == X509_V_ERR_CERT_HAS_EXPIRED)
            snprintf(buf, sizeof(buf), "broker certificate has expired");
        else if (v == X509_V_ERR_CERT_NOT_YET_VALID)
            snprintf(buf, sizeof(buf), "broker certificate not valid yet (is the clock set?)");
    }
    pthread_mutex_lock(&l->mx);
    /* Keep the most specific line: the library's own host name check, else the
     * first OpenSSL error, else the first one seen. */
    bool host = strstr(buf, "host name") != NULL, have_host = strstr(l->tls_text, "host name") != NULL;
    if (!have_host && (!l->tls_text[0] || host || strstr(str, "OpenSSL Error[0]")))
        snprintf(l->tls_text, sizeof(l->tls_text), "%s", buf);
    pthread_mutex_unlock(&l->mx);
}

/* The reason of a failed attempt: what TLS said, else the library result. */
static void attempt_failed(mql_t *l, int rc)
{
    if (l->tls_text[0]) {
        set_err(l, MQL_E_TLS, tls_words(l->tls_text));
        fprintf(stderr, "[%s] TLS: %s\n", l->name, l->tls_text);
        l->tls_text[0] = 0;
    } else if (l->tls_on && !l->st.connected &&
               (rc == MOSQ_ERR_PROTOCOL || rc == MOSQ_ERR_CONN_LOST || rc == MOSQ_ERR_TLS ||
                (rc == MOSQ_ERR_ERRNO && (errno == EPROTO || errno == ECONNRESET)))) {
        /* hung up during the handshake, typically a plain MQTT port */
        set_err(l, MQL_E_TLS, "TLS handshake failed: does this port use TLS?");
    } else {
        set_err_rc(l, rc);
    }
}

static bool file_ok(const char *p) { return access(p, R_OK) == 0; }
static bool dir_ok(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }

static void tls_setup(mql_t *l, const mqc_config_t *c)
{
    char pca[256], pcert[256], pkey[256], pdir[256];
    mqc_tls_path(c, MQC_TLS_CA, pca, sizeof(pca));
    mqc_tls_path(c, MQC_TLS_CERT, pcert, sizeof(pcert));
    mqc_tls_path(c, MQC_TLS_KEY, pkey, sizeof(pkey));
    mqc_tls_path(c, "", pdir, sizeof(pdir));
    bool ca = file_ok(pca), cert = file_ok(pcert), key = file_ok(pkey);
    if (cert != key) {
        set_err(l, MQL_E_TLS, cert ? "client certificate without its key" : "client key without its certificate");
        l->tls_bad = true;
        return;
    }
    /* No CA of our own: the system store (also when not verifying, it must load). */
    const char *capath = ca ? NULL : dir_ok(MQC_TLS_SYSTEM_CAS) ? MQC_TLS_SYSTEM_CAS : pdir;
    int rc = mosquitto_tls_set(l->m, ca ? pca : NULL, capath, cert ? pcert : NULL, key ? pkey : NULL, NULL);
    if (rc == MOSQ_ERR_SUCCESS) rc = mosquitto_tls_opts_set(l->m, c->tls_verify ? 1 : 0, NULL, NULL);
    if (rc == MOSQ_ERR_SUCCESS) rc = mosquitto_tls_insecure_set(l->m, !c->tls_verify);
    if (rc != MOSQ_ERR_SUCCESS) {
        set_err(l, MQL_E_TLS, mosquitto_strerror(rc));
        l->tls_bad = true;
        return;
    }
    fprintf(stderr, "[%s] TLS on: CA %s, %s the broker, %s\n", l->name, ca ? "own" : "system store",
            c->tls_verify ? "checking" : "NOT checking", cert ? "client certificate" : "no client certificate");
}

static void on_connect(struct mosquitto *m, void *ud, int rc)
{
    mql_t *l = ud;
    pthread_mutex_lock(&l->mx);
    if (rc == 0) {
        l->st.connected = true;
        l->st.connects++;
        l->backoff_s = 1;
        l->new_connect = true;
        l->held = true;                           /* until the owner sent status / births */
        set_err(l, MQL_E_NONE, "");
        for (int i = 0; i < l->o.n_subs; i++) {
            int r = mosquitto_subscribe(m, NULL, l->subs[i], 1);
            if (r != MOSQ_ERR_SUCCESS)
                fprintf(stderr, "[%s] cannot subscribe to %s: %s\n", l->name, l->subs[i], mosquitto_strerror(r));
        }
        fprintf(stderr, "[%s] connected to %s:%d, %u messages waiting\n", l->name, l->host, l->port, l->q.count);
    } else {
        set_err(l, rc == 4 || rc == 5 ? MQL_E_AUTH : MQL_E_REFUSED, mosquitto_connack_string(rc));
        l->err_this_try = true;
        fprintf(stderr, "[%s] broker refused the connection: %s\n", l->name, mosquitto_connack_string(rc));
    }
    pthread_mutex_unlock(&l->mx);
}

static void on_publish(struct mosquitto *m, void *ud, int mid)
{
    mql_t *l = ud;
    (void)m;
    pthread_mutex_lock(&l->mx);
    if (mqq_ack(&l->q, mid)) {
        l->st.sent++;
        l->st.last_ok_ms = wall_ms();
    } else if (mid == l->last_mid && mid) {
        l->last_acked = true;
        pthread_cond_broadcast(&l->cv);
    }
    pthread_mutex_unlock(&l->mx);
}

static void on_message(struct mosquitto *m, void *ud, const struct mosquitto_message *msg)
{
    mql_t *l = ud;
    (void)m;
    if (l->o.on_message) l->o.on_message(l->o.ud, msg->topic, msg->payload, (size_t)msg->payloadlen);
}

/* Sleep for the backoff, or until stopped. Doubles it up to 60 s. */
static void backoff_wait(mql_t *l)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += l->backoff_s;
    long ns = t.tv_nsec + (long)l->o.stagger_ms * 1000000L;
    t.tv_sec += ns / 1000000000L;
    t.tv_nsec = ns % 1000000000L;
    while (!l->stop && pthread_cond_timedwait(&l->cv, &l->mx, &t) == 0) {}
    l->backoff_s = l->backoff_s * 2 > 60 ? 60 : l->backoff_s * 2;
}

static void *net_thread(void *arg)
{
    mql_t *l = arg;
    bool first = true;
    pthread_mutex_lock(&l->mx);
    while (!l->stop) {
        if (l->tls_bad) {                          /* settings unusable: wait for a restart */
            pthread_cond_wait(&l->cv, &l->mx);
            continue;
        }
        l->err_this_try = false;
        l->tls_text[0] = 0;
        pthread_mutex_unlock(&l->mx);
        if (l->o.before_connect) l->o.before_connect(l->o.ud, l);
        /* Non-blocking TCP connect: a host that never answers times out after the
         * keep-alive in the loop below, and a stop is seen within 200 ms. Only the
         * name lookup still blocks (mql_stop does not wait for it). */
        int rc = first ? mosquitto_connect_async(l->m, l->host, l->port, l->keepalive) : mosquitto_reconnect_async(l->m);
        int saved = errno;
        pthread_mutex_lock(&l->mx);
        if (rc != MOSQ_ERR_SUCCESS) {
            errno = saved;
            attempt_failed(l, rc);
            fprintf(stderr, "[%s] cannot connect to %s:%d: %s; next try in %d s\n", l->name, l->host, l->port,
                    l->st.err_text, l->backoff_s);
            backoff_wait(l);
            continue;
        }
        first = false;
        while (!l->stop) {
            pthread_mutex_unlock(&l->mx);
            rc = mosquitto_loop(l->m, 200, 1);
            saved = errno;
            pthread_mutex_lock(&l->mx);
            if (rc != MOSQ_ERR_SUCCESS) break;
        }
        bool was = l->st.connected;
        l->st.connected = false;
        /* QoS 1: libmosquitto keeps unacknowledged messages and sends them again
         * (same mid, so on_publish still acks them here); a requeue would send
         * each one twice. QoS 0: it drops them, so send them again ourselves. */
        if (l->qos == 0) mqq_requeue(&l->q);
        if (l->stop) break;
        if (!l->err_this_try) {                    /* else on_connect said why */
            errno = saved;
            if (!was && rc == MOSQ_ERR_KEEPALIVE && !l->tls_text[0]) set_err(l, MQL_E_TIMEOUT, "no answer from the broker");
            else attempt_failed(l, rc);
        }
        fprintf(stderr, "[%s] %s %s:%d%s: %s; next try in %d s\n", l->name, was ? "link to" : "cannot connect to", l->host, l->port,
                was ? " down" : "", l->st.err_text, l->backoff_s);
        backoff_wait(l);
    }
    pthread_mutex_unlock(&l->mx);
    return NULL;
}

mql_t *mql_start(const mqc_config_t *c, const mql_opts_t *o)
{
    mql_t *l = calloc(1, sizeof(*l));
    if (!l) return NULL;
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&l->mx, &a);
    pthread_cond_init(&l->cv, NULL);
    mqq_init(&l->q);
    l->o = *o;
    snprintf(l->name, sizeof(l->name), "%s", o->name ? o->name : "MQTT");
    for (int i = 0; i < o->n_subs && i < MQL_MAX_SUBS; i++) l->subs[i] = strdup(o->subs[i]);
    l->o.n_subs = o->n_subs < MQL_MAX_SUBS ? o->n_subs : MQL_MAX_SUBS;
    snprintf(l->host, sizeof(l->host), "%s", c->host);
    l->port = c->port;
    l->keepalive = c->keepalive_s;
    l->qos = o->qos;
    l->backoff_s = 1;

    pthread_mutex_lock(&g_lib_mx);
    if (g_lib_users++ == 0) mosquitto_lib_init();
    pthread_mutex_unlock(&g_lib_mx);
    l->m = mosquitto_new(o->client_id, true, l);
    if (!l->m) { fprintf(stderr, "[%s] out of memory\n", l->name); return NULL; }
    mosquitto_threaded_set(l->m, true);
    mosquitto_connect_callback_set(l->m, on_connect);
    mosquitto_publish_callback_set(l->m, on_publish);
    mosquitto_message_callback_set(l->m, on_message);
    if (o->will_topic)
        mosquitto_will_set(l->m, o->will_topic, (int)o->will_len, o->will, o->will_qos, o->will_retain);
    if (c->username[0]) mosquitto_username_pw_set(l->m, c->username, c->password_set ? c->password : NULL);
    mosquitto_log_callback_set(l->m, on_log);
    l->tls_on = c->tls;
    if (c->tls) tls_setup(l, c);
    if (l->tls_bad) fprintf(stderr, "[%s] TLS settings not usable: %s; not connecting\n", l->name, l->st.err_text);

    l->running = pthread_create(&l->thread, NULL, net_thread, l) == 0;
    return l;
}

void mql_set_will(mql_t *l, const char *topic, const void *payload, size_t len, int qos, bool retain)
{
    int rc = mosquitto_will_set(l->m, topic, (int)len, payload, qos, retain);
    if (rc != MOSQ_ERR_SUCCESS) fprintf(stderr, "[%s] cannot set the will: %s\n", l->name, mosquitto_strerror(rc));
}

uint32_t mql_clear(mql_t *l)
{
    pthread_mutex_lock(&l->mx);
    uint32_t n = mqq_clear(&l->q);
    l->st.dropped += n;
    pthread_mutex_unlock(&l->mx);
    return n;
}

void mql_reconnect(mql_t *l)
{
    pthread_mutex_lock(&l->mx);
    if (l->st.connected) mosquitto_disconnect(l->m);
    pthread_mutex_unlock(&l->mx);
}

void mql_stop(mql_t *l, const char *last_topic, const void *last, size_t last_len, bool last_retain)
{
    if (!l) return;
    pthread_mutex_lock(&l->mx);
    if (l->st.connected) {                       /* tell subscribers ourselves */
        if (last_topic) {
            int rc = mosquitto_publish(l->m, &l->last_mid, last_topic, (int)last_len, last, 1, last_retain);
            if (rc == MOSQ_ERR_SUCCESS) {
                struct timespec t;
                clock_gettime(CLOCK_REALTIME, &t);
                t.tv_sec += 2;
                while (!l->last_acked && pthread_cond_timedwait(&l->cv, &l->mx, &t) == 0) {}
            }
        }
        mosquitto_disconnect(l->m);
    }
    l->stop = true;
    pthread_cond_broadcast(&l->cv);
    pthread_mutex_unlock(&l->mx);
    if (l->running) {
        /* The thread leaves within 200 ms, unless it is stuck in a name lookup:
         * then leave it, the process is ending anyway. */
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_sec += 2;
        if (pthread_timedjoin_np(l->thread, NULL, &t) != 0) {
            fprintf(stderr, "[%s] network thread busy (name lookup?); not waiting for it\n", l->name);
            return;
        }
    }
    mosquitto_destroy(l->m);
    pthread_mutex_lock(&g_lib_mx);
    if (--g_lib_users == 0) mosquitto_lib_cleanup();
    pthread_mutex_unlock(&g_lib_mx);
    mqq_free(&l->q);
    for (int i = 0; i < l->o.n_subs; i++) free(l->subs[i]);
    pthread_mutex_destroy(&l->mx);
    pthread_cond_destroy(&l->cv);
    free(l);
}

int mql_push(mql_t *l, const char *topic, const void *payload, size_t len)
{
    pthread_mutex_lock(&l->mx);
    int rc;
    if (len > MQL_MAX_PAYLOAD) {
        l->st.too_big++;
        rc = -1;
    } else {
        rc = mqq_push(&l->q, topic, payload, len);
        if (rc == 1) l->st.dropped++;
    }
    pthread_mutex_unlock(&l->mx);
    return rc;
}

int mql_publish(mql_t *l, const char *topic, const void *payload, size_t len, int qos, bool retain)
{
    pthread_mutex_lock(&l->mx);
    int rc = -1;
    if (l->st.connected) {
        int r = mosquitto_publish(l->m, NULL, topic, (int)len, payload, qos, retain);
        if (r == MOSQ_ERR_SUCCESS) rc = 0;
        else fprintf(stderr, "[%s] cannot publish %s: %s\n", l->name, topic, mosquitto_strerror(r));
    }
    pthread_mutex_unlock(&l->mx);
    return rc;
}

bool mql_take_connect(mql_t *l)
{
    pthread_mutex_lock(&l->mx);
    bool r = l->new_connect && l->st.connected;
    l->new_connect = false;
    pthread_mutex_unlock(&l->mx);
    return r;
}

void mql_release(mql_t *l)
{
    pthread_mutex_lock(&l->mx);
    l->held = false;
    pthread_mutex_unlock(&l->mx);
}

void mql_pump(mql_t *l)
{
    pthread_mutex_lock(&l->mx);
    for (int i = 0; i < MQL_PER_PUMP && l->st.connected && !l->held && l->q.in_flight < MQL_WINDOW; i++) {
        mqq_msg_t *msg = mqq_next(&l->q);
        if (!msg) break;
        int mid = 0;
        size_t n = msg->len;
        char *alt = l->o.on_send ? l->o.on_send(l->o.ud, msg->payload, msg->len, &n) : NULL;
        int rc = mosquitto_publish(l->m, &mid, msg->topic, (int)n, alt ? alt : msg->payload, l->qos, false);
        free(alt);
        if (rc != MOSQ_ERR_SUCCESS) break;          /* link going down; the loop thread notices */
        mqq_sent(&l->q, msg, mid);
    }
    pthread_mutex_unlock(&l->mx);
}

void mql_status(mql_t *l, mql_status_t *out)
{
    pthread_mutex_lock(&l->mx);
    *out = l->st;
    out->buffered = l->q.count;
    pthread_mutex_unlock(&l->mx);
}
