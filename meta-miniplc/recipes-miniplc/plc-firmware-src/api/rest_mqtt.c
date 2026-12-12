/* Settings and status of the two MQTT services, see rest_mqtt.h. The checks are the
 * publisher's own (mqtt-common/mqtt_config.c), so what is saved here is exactly
 * what mqtt-publisher accepts. The two differ only in this file's svc_t table:
 * a save writes one settings file and restarts one service, never the other. */
#include "rest_mqtt.h"
#include "rest_util.h"
#include "core/tag_registry.h"
#include "mqtt_config.h"

#include <mdcu_pool.h>
#include <mdcu_regmap.h>
#include <mdcu_tag.h>

#include <civetweb.h>
#include <errno.h>
#include <json-c/json.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define STATUS_MAX_AGE_MS 5000

typedef struct {
    mqc_kind_t  kind;
    const char *config, *status, *init;
    const char *tls_dir;
    const char *ca, *cert, *key;
    uint32_t    alive_reg;
    int       (*load)(const char *, mqc_config_t *, char *, size_t);
    int       (*parse)(struct json_object *, mqc_config_t *, char *, size_t);
    void      (*defaults)(mqc_config_t *);
} svc_t;

static const svc_t k_json = {
    MQC_KIND_JSON, MQC_CONFIG_FILE, "/run/mqtt-publisher.json", "/etc/init.d/mqtt-publisher",
    MQC_TLS_DIR, MQC_TLS_DIR "/" MQC_TLS_CA, MQC_TLS_DIR "/" MQC_TLS_CERT, MQC_TLS_DIR "/" MQC_TLS_KEY,
    MDCU_SYS_MQT_ALIVE_SEC, mqc_load, mqc_parse, mqc_defaults,
};
static const svc_t k_spb = {
    MQC_KIND_SPB, MQC_SPB_CONFIG_FILE, "/run/sparkplug-publisher.json", "/etc/init.d/sparkplug-publisher",
    MQC_SPB_TLS_DIR, MQC_SPB_TLS_DIR "/" MQC_TLS_CA, MQC_SPB_TLS_DIR "/" MQC_TLS_CERT, MQC_SPB_TLS_DIR "/" MQC_TLS_KEY,
    MDCU_SYS_SPB_ALIVE_SEC, mqc_spb_load, mqc_spb_parse, mqc_spb_defaults,
};

static mqc_config_t s_cfg;          /* big (16 rules x 64 tags): not on a civetweb stack */
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;   /* s_cfg and the statics below */

static int64_t wall_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static bool publisher_alive(const svc_t *v)
{
    if (!mdcu_pool_is_open()) return false;
    struct timespec t;
    uint32_t seen = mdcu_get_u32(v->alive_reg);
    clock_gettime(CLOCK_MONOTONIC, &t);
    return seen != 0 && (uint32_t)t.tv_sec - seen <= MDCU_SYS_MQT_ALIVE_MAX_SEC;
}

/* Tag groups in table order ("meter1" of "meter1.e_imp"), not mqtt itself. */
static uint32_t tag_groups(char groups[][MQC_TAG_LEN], uint32_t max)
{
    uint32_t n = 0, count = mdcu_pool_is_open() ? mdcu_tag_count() : 0;
    for (uint32_t i = 0; i < count && n < max; i++) {
        mdcu_tag_ref_t r;
        mdcu_tag_desc_t d;
        if (mdcu_tag_at(i, &r) != 0 || mdcu_tag_desc(&r, &d) != 0) continue;
        const char *dot = strchr(d.id, '.');
        if (!dot) continue;
        char g[MQC_TAG_LEN];
        snprintf(g, sizeof(g), "%.*s", (int)(dot - d.id), d.id);
        if (!strcmp(g, "mqtt")) continue;
        bool seen = false;
        for (uint32_t k = 0; k < n && !seen; k++) seen = !strcmp(groups[k], g);
        if (!seen) snprintf(groups[n++], MQC_TAG_LEN, "%s", g);
    }
    return n;
}

static void restart_publisher(const svc_t *v)
{
    char cmd[96];
    if (access(v->init, X_OK) != 0) return;
    snprintf(cmd, sizeof(cmd), "%s restart >/dev/null 2>&1", v->init);
    if (system(cmd) != 0) {}
}

/* ---- TLS files (design 03 §8): PEM text in "tlsFiles", never sent back ---------- */
#define TLS_FILE_MAX (32 * 1024)

static const char *const k_tls_key[3] = { "ca", "cert", "key" };

static const char *tls_path(const svc_t *v, size_t i) { return i == 0 ? v->ca : i == 1 ? v->cert : v->key; }

static struct json_object *tls_files_json(const svc_t *v)
{
    struct json_object *o = json_object_new_object();
    for (size_t i = 0; i < 3; i++)
        json_object_object_add(o, k_tls_key[i], json_object_new_boolean(access(tls_path(v, i), F_OK) == 0));
    return o;
}

/* Check "tlsFiles" of a POST: { "ca": PEM | "" (remove), ... }, a missing key
 * keeps the file. want[i]: 0 keep, 1 write text[i], 2 remove. */
static int tls_files_check(const svc_t *sv, struct json_object *doc, int want[3], const char *text[3], char *err, size_t en)
{
    struct json_object *tf, *v;
    memset(want, 0, 3 * sizeof(int));
    if (!json_object_object_get_ex(doc, "tlsFiles", &tf) || json_object_is_type(tf, json_type_null)) return 0;
    if (!json_object_is_type(tf, json_type_object)) { snprintf(err, en, "tlsFiles: must be an object"); return -1; }
    for (size_t i = 0; i < 3; i++) {
        if (!json_object_object_get_ex(tf, k_tls_key[i], &v) || json_object_is_type(v, json_type_null)) continue;
        if (!json_object_is_type(v, json_type_string)) { snprintf(err, en, "tlsFiles.%s: must be text", k_tls_key[i]); return -1; }
        const char *t = json_object_get_string(v);
        size_t n = strlen(t);
        if (!n) { want[i] = 2; continue; }
        if (n > TLS_FILE_MAX) { snprintf(err, en, "tlsFiles.%s: too big (at most 32 kB)", k_tls_key[i]); return -1; }
        if (i == 2) {
            if (!strstr(t, "-----BEGIN") || !strstr(t, "PRIVATE KEY-----")) {
                snprintf(err, en, "tlsFiles.key: not a PEM private key"); return -1;
            }
            if (strstr(t, "ENCRYPTED")) {
                snprintf(err, en, "tlsFiles.key: the key has a pass phrase; give it without one"); return -1;
            }
        } else if (!strstr(t, "-----BEGIN CERTIFICATE-----") || !strstr(t, "-----END CERTIFICATE-----")) {
            snprintf(err, en, "tlsFiles.%s: not a PEM certificate", k_tls_key[i]); return -1;
        }
        want[i] = 1;
        text[i] = t;
    }
    bool cert = want[1] == 1 || (want[1] == 0 && access(sv->cert, F_OK) == 0);
    bool key = want[2] == 1 || (want[2] == 0 && access(sv->key, F_OK) == 0);
    if (cert != key) { snprintf(err, en, "tlsFiles: the client certificate and its key go together"); return -1; }
    return 0;
}

static int tls_files_apply(const svc_t *v, const int want[3], const char *text[3])
{
    if (mkdir(v->tls_dir, 0700) != 0 && errno != EEXIST) return -1;
    for (size_t i = 0; i < 3; i++) {
        if (want[i] == 1 && tag_write_file(tls_path(v, i), text[i], 0600) != 0) return -1;
        if (want[i] == 2 && unlink(tls_path(v, i)) != 0 && errno != ENOENT) return -1;
    }
    return 0;
}

/* What empty fields of this service come out as. */
static struct json_object *defaults_json(const svc_t *v)
{
    static mqc_config_t t;
    char b[MQC_TOPIC_LEN + 80];
    struct json_object *d = json_object_new_object();
    v->defaults(&t);
    /* base topic and JSON client id follow the client id in use */
    snprintf(t.client_id, sizeof(t.client_id), "%s", v->kind == MQC_KIND_JSON ? s_cfg.client_id : "");
    if (v->kind == MQC_KIND_JSON) {
        mqc_base_topic(&t, b, sizeof(b));
        json_object_object_add(d, "baseTopic", json_object_new_string(b));
        t.client_id[0] = 0;
    } else {
        mqc_spb_edge_node_id(&t, b, sizeof(b));
        json_object_object_add(d, "edgeNodeId", json_object_new_string(b));
        json_object_object_add(d, "groupId", json_object_new_string(MQC_SPB_DEFAULT_GROUP));
        json_object_object_add(d, "minIntervalMs", json_object_new_int(MQC_SPB_MIN_INTERVAL_MS));
    }
    mqc_client_id(&t, b, sizeof(b));
    json_object_object_add(d, "clientId", json_object_new_string(b));
    return d;
}

static int get_settings(struct mg_connection *conn, const svc_t *v)
{
    char err[256];
    bool saved = access(v->config, F_OK) == 0;
    if (v->load(v->config, &s_cfg, err, sizeof(err)) != 0)
        v->defaults(&s_cfg);       /* a hand-edited file the publisher refuses: show it as off with the reason */
    else
        err[0] = 0;
    struct json_object *lim = json_object_new_object(), *tg = NULL;
    json_object_object_add(lim, "buffer", json_object_new_int(1024));
    if (v->kind == MQC_KIND_JSON) {
        if (!saved) {                               /* §6.5: suggest one rule per group */
            static char groups[MQC_MAX_RULES][MQC_TAG_LEN];
            const char *gp[MQC_MAX_RULES];
            uint32_t n = tag_groups(groups, MQC_MAX_RULES);
            for (uint32_t i = 0; i < n; i++) gp[i] = groups[i];
            mqc_default_rules(&s_cfg, gp, n);
        }
        json_object_object_add(lim, "rules", json_object_new_int(MQC_MAX_RULES));
        json_object_object_add(lim, "tagItems", json_object_new_int(MQC_MAX_TAG_ITEMS));
        json_object_object_add(lim, "ranges", json_object_new_int(MQC_MAX_RANGES));
        json_object_object_add(lim, "registers", json_object_new_int(MQC_MAX_REGS));
        json_object_object_add(lim, "periodMinSec", json_object_new_int(MQC_PERIOD_MIN_S));
        json_object_object_add(lim, "periodMaxSec", json_object_new_int(MQC_PERIOD_MAX_S));
    } else {
        static char groups[MQC_SPB_MAX_GROUPS][MQC_TAG_LEN];
        uint32_t n = tag_groups(groups, MQC_SPB_MAX_GROUPS);
        tg = json_object_new_array();
        for (uint32_t i = 0; i < n; i++) json_object_array_add(tg, json_object_new_string(groups[i]));
    }
    struct json_object *o = mqc_to_json(&s_cfg, false);
    if (tg) json_object_object_add(o, "tagGroups", tg);
    json_object_object_add(o, "defaults", defaults_json(v));
    json_object_object_add(o, "tlsFiles", tls_files_json(v));
    json_object_object_add(o, "saved", json_object_new_boolean(saved));
    if (err[0]) json_object_object_add(o, "fileError", json_object_new_string(err));
    json_object_object_add(o, "limits", lim);
    rest_reply_json(conn, 200, o);
    return 200;
}

static int post_settings(struct mg_connection *conn, const svc_t *v)
{
    struct json_object *doc = rest_read_json(conn, 256 * 1024), *pw = NULL;
    if (!doc) return 400;
    char err[256];
    static mqc_config_t old;
    /* No "password" key: keep the stored one. "password": "" clears it. */
    if (!json_object_object_get_ex(doc, "password", &pw)) {
        if (v->load(v->config, &old, err, sizeof(err)) == 0 && old.password_set)
            json_object_object_add(doc, "password", json_object_new_string(old.password));
    }
    int want[3];
    const char *text[3] = { NULL, NULL, NULL };
    bool ok = tls_files_check(v, doc, want, text, err, sizeof(err)) == 0 && v->parse(doc, &s_cfg, err, sizeof(err)) == 0;
    if (ok) {
        const svc_t *other = v == &k_json ? &k_spb : &k_json;
        char e[8];
        if (other->load(other->config, &old, e, sizeof(e)) == 0 && mqc_same_client(&s_cfg, &old)) {
            snprintf(err, sizeof(err), "clientId: %s uses the same one on this broker, which would keep dropping one of them",
                     v == &k_json ? "Sparkplug B" : "JSON");
            ok = false;
        }
    }
    if (!ok) {
        json_object_put(doc);
        rest_reply_error(conn, 400, err);
        return 400;
    }
    if (tls_files_apply(v, want, text) != 0) {          /* text points into doc: before the put */
        json_object_put(doc);
        rest_reply_error(conn, 500, "cannot write the TLS files");
        return 500;
    }
    json_object_put(doc);
    struct json_object *out = mqc_to_json(&s_cfg, true);
    int rc = tag_write_file(v->config, json_object_to_json_string_ext(out, JSON_C_TO_STRING_PRETTY), 0600);
    json_object_put(out);
    if (rc != 0) {
        rest_reply_error(conn, 500, "cannot write the settings");
        return 500;
    }
    restart_publisher(v);
    out = mqc_to_json(&s_cfg, false);
    json_object_object_add(out, "tlsFiles", tls_files_json(v));
    rest_reply_json(conn, 200, out);
    return 200;
}

static int handle_settings(struct mg_connection *conn, void *cb)
{
    const svc_t *v = cb;
    if (rest_options(conn)) return 204;
    const char *m = mg_get_request_info(conn)->request_method;
    int rc = 0;
    pthread_mutex_lock(&s_lock);
    if (!strcmp(m, "GET")) rc = get_settings(conn, v);
    else if (!strcmp(m, "POST")) rc = post_settings(conn, v);
    pthread_mutex_unlock(&s_lock);
    if (rc) return rc;
    rest_reply_error(conn, 405, "method not allowed");
    return 405;
}

static int handle_status(struct mg_connection *conn, void *cb)
{
    const svc_t *v = cb;
    if (rest_options(conn)) return 204;
    if (strcmp(mg_get_request_info(conn)->request_method, "GET")) {
        rest_reply_error(conn, 405, "method not allowed");
        return 405;
    }
    bool alive = publisher_alive(v);
    struct json_object *o = alive ? json_object_from_file(v->status) : NULL, *ts = NULL;
    if (o && (!json_object_object_get_ex(o, "ts", &ts) || llabs(wall_ms() - json_object_get_int64(ts)) > STATUS_MAX_AGE_MS)) {
        json_object_put(o);                          /* left over from a crashed worker */
        o = NULL;
    }
    if (!o) {
        char err[8];
        pthread_mutex_lock(&s_lock);
        bool on = v->load(v->config, &s_cfg, err, sizeof(err)) == 0 && s_cfg.enabled;
        pthread_mutex_unlock(&s_lock);
        o = json_object_new_object();
        json_object_object_add(o, "enabled", json_object_new_boolean(on));
        json_object_object_add(o, "state", json_object_new_string(on ? "stopped" : "off"));
        if (v->kind == MQC_KIND_JSON) json_object_object_add(o, "rules", json_object_new_array());
    }
    json_object_object_add(o, "running", json_object_new_boolean(alive));
    rest_reply_json(conn, 200, o);
    return 200;
}

void rest_mqtt_register(struct mg_context *ctx)
{
    /* civetweb takes the longest match, so .../status is not caught by the parent */
    mg_set_request_handler(ctx, "/api/config/mqtt/status", handle_status, (void *)&k_json);
    mg_set_request_handler(ctx, "/api/config/mqtt", handle_settings, (void *)&k_json);
    mg_set_request_handler(ctx, "/api/config/sparkplug/status", handle_status, (void *)&k_spb);
    mg_set_request_handler(ctx, "/api/config/sparkplug", handle_settings, (void *)&k_spb);
}
