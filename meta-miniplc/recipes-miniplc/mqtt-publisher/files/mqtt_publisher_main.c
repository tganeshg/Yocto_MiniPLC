/*
 * mqtt-publisher --- FlexiDon iX MQTT connector.
 *
 * One program, two services, each its own process with its own broker, login,
 * certificates and settings file, so saving or a fault of one never touches the
 * other's connection or buffer:
 *   mqtt-publisher               JSON by rules (design 03), /etc/plc/mqtt.json
 *   mqtt-publisher --sparkplug   Sparkplug B edge node (design 04), /etc/plc/sparkplug.json
 *
 * The settings are read once at start (plc-firmware restarts the service after a
 * save). Every 100 ms it samples the rules' triggers (JSON) or the tags (Sparkplug);
 * mqtt_link sends on its own thread.
 * Status: MDCU_SYS_MQT_* / MDCU_SYS_SPB_* and the tags mqtt.* in the pool (for the HMI
 * and the PLC), and in a status file (for plc-firmware), twice a second.
 *
 *   mqtt-publisher [--sparkplug] [--config FILE] [--status FILE]   other files (tests)
 *   mqtt-publisher --version
 *   mqtt-publisher --hello HOST [PORT] [BASE]   one retained status message, then exit
 */
#define _GNU_SOURCE
#include "driver_main.h"
#include "mqtt_config.h"
#include "mqtt_link.h"
#include "mqtt_rules.h"
#include "mqtt_source.h"
#include "spb_node.h"

#include <mdcu_pool.h>
#include <mdcu_regmap.h>
#include <mdcu_tag.h>
#include <mosquitto.h>
#include <json-c/json.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TICK_MS 100
#define CLOCK_SET_MS 978307200000LL     /* 2001-01-01: earlier means the clock was never set */
#define STATUS_EVERY 5                  /* ticks: 500 ms */
#ifndef MQTT_STATUS_FILE
#define MQTT_STATUS_FILE "/run/mqtt-publisher.json"
#endif
#ifndef SPB_STATUS_FILE
#define SPB_STATUS_FILE "/run/sparkplug-publisher.json"
#endif

typedef struct {
    mqc_rule_t     *cfg;
    char            topic[MQC_TOPIC_LEN * 2];
    mqs_rule_t      src;
    mqr_period_t    period;
    mqr_bit_t       bit;
    mqr_range_t     range;
    mqr_limit_t     limit;
    struct json_object *held_cause;    /* a trigger waiting for the once-per-second limit */
    uint64_t        fired, suppressed;
    int64_t         last_fired_ms;     /* wall clock, 0 = never */
} rule_rt_t;

static bool         g_sparkplug;              /* which service this process is */
static const char  *g_config_path;
static const char  *g_status_path;
static mqc_config_t g_cfg;
static rule_rt_t    g_rules[MQC_MAX_RULES];
static bool         g_on;
static uint32_t     g_gen;
static uint64_t     g_seq;
static char         g_base[MQC_TOPIC_LEN + 80];
static mql_status_t g_last;
static char         g_client_id[MQC_ID_LEN];
static int64_t      g_last_fire_ms;
static mql_t       *g_json;                   /* the JSON link (design 03) */
static spn_t       *g_spb;                    /* the Sparkplug B edge node (design 04) */
static char        *g_meta;                   /* retained <base>/meta, sent on every connect */
static char         g_status_topic[MQC_TOPIC_LEN + 96], g_meta_topic[MQC_TOPIC_LEN + 96];
static unsigned     g_ticks;
static char         g_cfg_err[256];

static int64_t clock_ms(clockid_t c)
{
    struct timespec t;
    clock_gettime(c, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* 47.078, not 47.078000000000003 (same as the values) */
static struct json_object *num(double v)
{
    char b[32];
    snprintf(b, sizeof(b), "%.12g", v);
    return json_object_new_double_s(v, b);
}

static const char *ref_name(const mqc_ref_t *r, char *buf, size_t n)
{
    if (r->reg >= 0) snprintf(buf, n, "R%d", r->reg);
    else snprintf(buf, n, "%s", r->tag);
    return buf;
}

/* ---- meta ------------------------------------------------------------------ */

static void add_meta_tag(struct json_object *tags, const mqs_tag_t *t)
{
    struct json_object *m = mqs_tag_meta(t);
    if (!m) return;
    const char *id = json_object_get_string(json_object_object_get(m, "id"));
    for (size_t i = 0; i < json_object_array_length(tags); i++)
        if (!strcmp(id, json_object_get_string(json_object_object_get(json_object_array_get_idx(tags, i), "id")))) {
            json_object_put(m);
            return;
        }
    json_object_array_add(tags, m);
}

static void publish_meta(void)
{
    struct json_object *o = json_object_new_object(), *tags = json_object_new_array();
    struct json_object *all = mqc_to_json(&g_cfg, false), *rules;
    int64_t now = clock_ms(CLOCK_REALTIME);
    json_object_object_add(o, "ts", now >= CLOCK_SET_MS ? json_object_new_int64(now) : NULL);
    json_object_object_add(o, "fw", json_object_new_string(MQTT_PUBLISHER_VERSION));
    for (uint32_t i = 0; i < g_cfg.n_rules; i++) {
        if (!g_rules[i].cfg->enabled) continue;
        add_meta_tag(tags, &g_rules[i].src.ref_tag);
        for (uint32_t k = 0; k < g_rules[i].src.n_data; k++) add_meta_tag(tags, &g_rules[i].src.data[k]);
    }
    json_object_object_add(o, "tags", tags);
    rules = json_object_get(json_object_object_get(all, "rules"));
    for (uint32_t i = 0; i < g_cfg.n_rules; i++)
        json_object_object_add(json_object_array_get_idx(rules, i), "fullTopic", json_object_new_string(g_rules[i].topic));
    json_object_object_add(o, "rules", rules);
    json_object_put(all);
    free(g_meta);
    g_meta = strdup(json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
    json_object_put(o);
    if (g_meta && g_json) (void)mql_publish(g_json, g_meta_topic, g_meta, strlen(g_meta), 1, true);   /* if connected */
}

/* After each connect, before the queue goes out: retained status and meta. */
static void json_connected(void)
{
    char st[160];
    snprintf(st, sizeof(st), "{\"online\":true,\"fw\":\"%s\",\"ts\":%lld}", MQTT_PUBLISHER_VERSION,
             (long long)clock_ms(CLOCK_REALTIME));
    (void)mql_publish(g_json, g_status_topic, st, strlen(st), 1, true);
    if (g_meta) (void)mql_publish(g_json, g_meta_topic, g_meta, strlen(g_meta), 1, true);
    mql_release(g_json);
}

static void resolve_all(void)
{
    g_gen = mqs_generation();
    for (uint32_t i = 0; i < g_cfg.n_rules; i++) {
        mqs_resolve(g_rules[i].cfg, &g_rules[i].src);
        rule_rt_t *r = &g_rules[i];
        if (r->src.n_wanted > r->src.n_data)
            fprintf(stderr, "[MQTT] rule %s: %u tags match, only the first %u are published\n",
                    r->cfg->name, r->src.n_wanted, r->src.n_data);
        if (r->cfg->method != MQC_PERIODIC && r->src.ref_tag.found == false &&
            (r->cfg->method == MQC_BIT ? r->cfg->trigger.reg : r->cfg->control.reg) < 0)
            fprintf(stderr, "[MQTT] rule %s: tag %s does not exist (yet); the rule waits\n", r->cfg->name,
                    r->cfg->method == MQC_BIT ? r->cfg->trigger.tag : r->cfg->control.tag);
    }
}

/* ---- data messages ------------------------------------------------------------ */

static void send_data(rule_rt_t *r, struct json_object *cause, uint32_t suppressed)
{
    struct json_object *o = json_object_new_object();
    int64_t now = clock_ms(CLOCK_REALTIME);
    json_object_object_add(o, "ts", now >= CLOCK_SET_MS ? json_object_new_int64(now) : NULL);
    json_object_object_add(o, "seq", json_object_new_int64((int64_t)++g_seq));
    json_object_object_add(o, "rule", json_object_new_string(r->cfg->name));
    if (suppressed) json_object_object_add(cause, "suppressed", json_object_new_int64(suppressed));
    json_object_object_add(o, "cause", cause);
    json_object_object_add(o, "values", mqs_values_json(&r->src));
    struct json_object *regs = mqs_registers_json(r->cfg);
    if (regs) json_object_object_add(o, "registers", regs);
    const char *s = json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN);
    size_t len = strlen(s);
    if (mql_push(g_json, r->topic, s, len) < 0 && len > MQL_MAX_PAYLOAD)
        fprintf(stderr, "[MQTT] rule %s: message of %zu bytes is over %d, not sent\n", r->cfg->name, len, MQL_MAX_PAYLOAD);
    r->fired++;
    r->suppressed += suppressed;
    r->last_fired_ms = g_last_fire_ms = now;
    json_object_put(o);
}

/* An event rule triggered: send now, or hold it for the once-per-second limit. */
static void trigger(rule_rt_t *r, struct json_object *cause, int64_t mono)
{
    if (mqr_limit_offer(&r->limit, mono)) {
        send_data(r, cause, 0);
    } else {
        if (r->held_cause) json_object_put(r->held_cause);
        r->held_cause = cause;                /* the latest state wins */
    }
}

static void sample_rule(rule_rt_t *r, int64_t wall, int64_t mono)
{
    const mqc_rule_t *c = r->cfg;
    char nm[MQC_TAG_LEN];
    switch (c->method) {
    case MQC_PERIODIC:
        if (mqr_period_due(&r->period, c->align ? wall : mono, c->period_s, c->align)) {
            struct json_object *cause = json_object_new_object();
            json_object_object_add(cause, "method", json_object_new_string("periodic"));
            json_object_object_add(cause, "periodSec", json_object_new_int((int)c->period_s));
            send_data(r, cause, 0);
        }
        return;
    case MQC_BIT: {
        bool v = false, good = mqs_read_bit(&c->trigger, &r->src.ref_tag, &v);
        int edge = mqr_bit_sample(&r->bit, good, v, c->edge);
        if (edge) {
            struct json_object *cause = json_object_new_object();
            json_object_object_add(cause, "method", json_object_new_string("bit"));
            json_object_object_add(cause, "trigger", json_object_new_string(ref_name(&c->trigger, nm, sizeof(nm))));
            if (c->trigger.bit >= 0) json_object_object_add(cause, "bit", json_object_new_int(c->trigger.bit));
            json_object_object_add(cause, "edge", json_object_new_string(edge == MQC_EDGE_RISING ? "rising" : "falling"));
            trigger(r, cause, mono);
        }
        break;
    }
    case MQC_LEAVE_RANGE:
    case MQC_ENTER_RANGE: {
        double v = 0;
        bool good = mqs_read_number(&c->control, &r->src.ref_tag, &v);
        mqr_range_ev_t ev = mqr_range_sample(&r->range, c->method, c->low, c->high, c->hysteresis, good, v);
        if (ev.fire) {
            struct json_object *cause = json_object_new_object();
            json_object_object_add(cause, "method", json_object_new_string(mqc_method_name(c->method)));
            json_object_object_add(cause, "control", json_object_new_string(ref_name(&c->control, nm, sizeof(nm))));
            json_object_object_add(cause, "value", num(v));
            json_object_object_add(cause, "low", num(c->low));
            json_object_object_add(cause, "high", num(c->high));
            json_object_object_add(cause, "side", json_object_new_string(mqr_zone_name(ev.zone)));
            if (ev.at_start) json_object_object_add(cause, "start", json_object_new_boolean(true));
            trigger(r, cause, mono);
        }
        break;
    }
    }
    uint32_t sup = 0;
    if (r->held_cause && mqr_limit_tick(&r->limit, mono, &sup)) {
        send_data(r, r->held_cause, sup);
        r->held_cause = NULL;
    }
}

/* ---- status: pool and file ------------------------------------------------------ */

static const char *const k_tag_ids[] = { "mqtt.connected", "mqtt.sent", "mqtt.buffered", "mqtt.dropped",
                                         "mqtt.spb_connected", "mqtt.spb_sent", "mqtt.spb_buffered", "mqtt.spb_dropped" };
#define N_TAGS 8
static mdcu_tag_ref_t g_tag[N_TAGS];
static bool           g_tag_ok[N_TAGS];
static uint32_t       g_tag_gen;

static uint16_t err_code(mql_err_t e)
{
    switch (e) {
    case MQL_E_NONE:     return MDCU_MQT_ERR_NONE;
    case MQL_E_DNS:      return MDCU_MQT_ERR_DNS;
    case MQL_E_REFUSED:  return MDCU_MQT_ERR_REFUSED;
    case MQL_E_AUTH:     return MDCU_MQT_ERR_AUTH;
    case MQL_E_TLS:      return MDCU_MQT_ERR_TLS;
    case MQL_E_TIMEOUT:  return MDCU_MQT_ERR_TIMEOUT;
    case MQL_E_LOST:     return MDCU_MQT_ERR_LOST;
    case MQL_E_PROTOCOL: return MDCU_MQT_ERR_PROTOCOL;
    default:             return MDCU_MQT_ERR_OTHER;
    }
}

static const char *state_name(const mql_status_t *s)
{
    if (!g_on) return "off";
    if (s->connected) return "connected";
    return s->err == MQL_E_NONE ? "connecting" : "error";
}

static void put_tag(int i, const uint16_t *w, uint32_t n)
{
    if (!g_tag_ok[i]) return;
    if (mdcu_tag_write(&g_tag[i], w, n) != 0 && errno == ESTALE)
        g_tag_ok[i] = mdcu_tag_find(k_tag_ids[i], &g_tag[i]) == 0 && mdcu_tag_write(&g_tag[i], w, n) == 0;
}

static void find_tags(void)
{
    uint32_t gen = mdcu_tag_generation();
    if (gen != g_tag_gen) {
        g_tag_gen = gen;
        for (int i = 0; i < N_TAGS; i++) g_tag_ok[i] = mdcu_tag_find(k_tag_ids[i], &g_tag[i]) == 0;
    }
}

static uint32_t alive_stamp(void)
{
    uint32_t alive = (uint32_t)(clock_ms(CLOCK_MONOTONIC) / 1000);
    return alive ? alive : 1u;
}

static void status_pool_json(const mql_status_t *s, int64_t wall)
{
    if (!mdcu_pool_is_open()) return;
    find_tags();
    uint16_t flags = (g_on ? MDCU_SYS_MQT_FLAG_ENABLED : 0) | (s->connected ? MDCU_SYS_MQT_FLAG_CONNECTED : 0) |
                     (wall < CLOCK_SET_MS ? MDCU_SYS_MQT_FLAG_NO_CLOCK : 0);
    uint16_t rules = 0;
    for (uint32_t i = 0; g_on && i < g_cfg.n_rules; i++) rules += g_cfg.rules[i].enabled;
    uint32_t sent = (uint32_t)s->sent, dropped = (uint32_t)s->dropped;
    uint16_t w2[2], conn = s->connected, buf = (uint16_t)s->buffered;
    (void)mdcu_set_u16(MDCU_SYS_MQT_FLAGS, flags);
    (void)mdcu_set_u16(MDCU_SYS_MQT_LAST_ERR, err_code(s->err));
    (void)mdcu_set_u16(MDCU_SYS_MQT_RULES, rules);
    (void)mdcu_set_u32(MDCU_SYS_MQT_LAST_OK_SEC, (uint32_t)(s->last_ok_ms / 1000));
    (void)mdcu_set_u32(MDCU_SYS_MQT_LAST_FIRE_SEC, (uint32_t)(g_last_fire_ms / 1000));
    put_tag(0, &conn, 1);
    w2[0] = (uint16_t)sent; w2[1] = (uint16_t)(sent >> 16);
    put_tag(1, w2, 2);
    put_tag(2, &buf, 1);
    w2[0] = (uint16_t)dropped; w2[1] = (uint16_t)(dropped >> 16);
    put_tag(3, w2, 2);
    /* the tags write the same registers; without a tag table keep them current anyway */
    if (!g_tag_ok[0]) (void)mdcu_set_u16(MDCU_SYS_MQT_CONNECTED, conn);
    if (!g_tag_ok[1]) (void)mdcu_set_u32(MDCU_SYS_MQT_SENT, sent);
    if (!g_tag_ok[2]) (void)mdcu_set_u16(MDCU_SYS_MQT_BUFFERED, buf);
    if (!g_tag_ok[3]) (void)mdcu_set_u32(MDCU_SYS_MQT_DROPPED, dropped);
    (void)mdcu_set_u32(MDCU_SYS_MQT_ALIVE_SEC, alive_stamp());
}

static void status_pool_spb(const spn_status_t *sp)
{
    if (!mdcu_pool_is_open()) return;
    find_tags();
    const spn_status_t p = *sp;
    uint16_t w2[2];
    uint16_t pflags = (g_on ? MDCU_SYS_MQT_FLAG_ENABLED : 0) | (p.link.connected ? MDCU_SYS_MQT_FLAG_CONNECTED : 0);
    uint16_t pconn = p.link.connected, pbuf = (uint16_t)p.link.buffered;
    uint32_t psent = (uint32_t)p.link.sent, pdrop = (uint32_t)p.link.dropped;
    (void)mdcu_set_u16(MDCU_SYS_SPB_FLAGS, pflags);
    (void)mdcu_set_u16(MDCU_SYS_SPB_LAST_ERR, err_code(p.link.err));
    (void)mdcu_set_u16(MDCU_SYS_SPB_METRICS, (uint16_t)p.metrics);
    (void)mdcu_set_u16(MDCU_SYS_SPB_DEVICES, (uint16_t)p.devices);
    (void)mdcu_set_u16(MDCU_SYS_SPB_BDSEQ, (uint16_t)p.bdseq);
    (void)mdcu_set_u32(MDCU_SYS_SPB_LAST_OK_SEC, (uint32_t)(p.link.last_ok_ms / 1000));
    (void)mdcu_set_u16(MDCU_SYS_SPB_REBIRTHS, (uint16_t)p.rebirths);
    put_tag(4, &pconn, 1);
    w2[0] = (uint16_t)psent; w2[1] = (uint16_t)(psent >> 16);
    put_tag(5, w2, 2);
    put_tag(6, &pbuf, 1);
    w2[0] = (uint16_t)pdrop; w2[1] = (uint16_t)(pdrop >> 16);
    put_tag(7, w2, 2);
    if (!g_tag_ok[4]) (void)mdcu_set_u16(MDCU_SYS_SPB_CONNECTED, pconn);
    if (!g_tag_ok[5]) (void)mdcu_set_u32(MDCU_SYS_SPB_SENT, psent);
    if (!g_tag_ok[6]) (void)mdcu_set_u16(MDCU_SYS_SPB_BUFFERED, pbuf);
    if (!g_tag_ok[7]) (void)mdcu_set_u32(MDCU_SYS_SPB_DROPPED, pdrop);
    (void)mdcu_set_u32(MDCU_SYS_SPB_ALIVE_SEC, alive_stamp());
}

static void status_file(const mql_status_t *s, const spn_status_t *p, int64_t wall)
{
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "ts", json_object_new_int64(wall));
    json_object_object_add(o, "pid", json_object_new_int((int)getpid()));
    json_object_object_add(o, "fw", json_object_new_string(MQTT_PUBLISHER_VERSION));
    json_object_object_add(o, "enabled", json_object_new_boolean(g_on));
    json_object_object_add(o, "state", json_object_new_string(g_on && g_sparkplug ? p->state : state_name(s)));
    if (g_cfg_err[0]) json_object_object_add(o, "configError", json_object_new_string(g_cfg_err));
    if (g_on) {
        char b[MQC_HOST_LEN + 8];
        snprintf(b, sizeof(b), "%s:%u", g_cfg.host, g_cfg.port);
        json_object_object_add(o, "broker", json_object_new_string(b));
        json_object_object_add(o, "clientId", json_object_new_string(g_client_id));
        json_object_object_add(o, "connected", json_object_new_boolean(s->connected));
        json_object_object_add(o, "err", json_object_new_string(mql_err_name(s->err)));
        json_object_object_add(o, "errText", json_object_new_string(s->err_text));
        json_object_object_add(o, "sent", json_object_new_int64((int64_t)s->sent));
        json_object_object_add(o, "buffered", json_object_new_int64(s->buffered));
        json_object_object_add(o, "capacity", json_object_new_int(1024));
        json_object_object_add(o, "dropped", json_object_new_int64((int64_t)s->dropped));
        json_object_object_add(o, "tooBig", json_object_new_int64((int64_t)s->too_big));
        json_object_object_add(o, "connects", json_object_new_int64((int64_t)s->connects));
        json_object_object_add(o, "lastOkMs", s->last_ok_ms ? json_object_new_int64(s->last_ok_ms) : NULL);
        json_object_object_add(o, "clockSet", json_object_new_boolean(wall >= CLOCK_SET_MS));
    }
    if (g_on && g_sparkplug) {
        json_object_object_add(o, "groupId", json_object_new_string(p->group));
        json_object_object_add(o, "edgeNodeId", json_object_new_string(p->node));
        json_object_object_add(o, "bdSeq", json_object_new_int((int)p->bdseq));
        json_object_object_add(o, "metrics", json_object_new_int((int)p->metrics));
        json_object_object_add(o, "devices", json_object_new_int((int)p->devices));
        json_object_object_add(o, "births", json_object_new_int((int)p->births));
        json_object_object_add(o, "rebirths", json_object_new_int((int)p->rebirths));
        json_object_object_add(o, "lastBirthMs", p->last_birth_ms ? json_object_new_int64(p->last_birth_ms) : NULL);
        if (g_cfg.spb.primary_host_id[0]) {
            json_object_object_add(o, "primaryHostId", json_object_new_string(g_cfg.spb.primary_host_id));
            json_object_object_add(o, "hostOnline", json_object_new_boolean(p->host_online));
        }
        struct json_object *rules = json_object_new_array();
        for (uint32_t i = 0; i < p->n_rules && i < g_cfg.n_rules; i++) {
            const mqc_rule_t *r = &g_cfg.rules[i];
            struct json_object *x = json_object_new_object();
            json_object_object_add(x, "name", json_object_new_string(r->name));
            json_object_object_add(x, "enabled", json_object_new_boolean(r->enabled));
            json_object_object_add(x, "method", json_object_new_string(mqc_method_name(r->method)));
            json_object_object_add(x, "fired", json_object_new_int64((int64_t)p->rules[i].fired));
            json_object_object_add(x, "lastMs", p->rules[i].last_ms ? json_object_new_int64(p->rules[i].last_ms) : NULL);
            json_object_object_add(x, "metrics", json_object_new_int((int)p->rules[i].metrics));
            json_object_array_add(rules, x);
        }
        json_object_object_add(o, "rules", rules);
    }
    if (!g_sparkplug) {
        struct json_object *rules = json_object_new_array();
        if (g_on) json_object_object_add(o, "baseTopic", json_object_new_string(g_base));
        for (uint32_t i = 0; g_on && i < g_cfg.n_rules; i++) {
            const rule_rt_t *r = &g_rules[i];
            struct json_object *x = json_object_new_object();
            json_object_object_add(x, "name", json_object_new_string(r->cfg->name));
            json_object_object_add(x, "enabled", json_object_new_boolean(r->cfg->enabled));
            json_object_object_add(x, "topic", json_object_new_string(r->topic));
            json_object_object_add(x, "fired", json_object_new_int64((int64_t)r->fired));
            json_object_object_add(x, "suppressed", json_object_new_int64((int64_t)r->suppressed));
            json_object_object_add(x, "lastFiredMs", r->last_fired_ms ? json_object_new_int64(r->last_fired_ms) : NULL);
            json_object_object_add(x, "tags", json_object_new_int((int)r->src.n_data));
            json_object_array_add(rules, x);
        }
        json_object_object_add(o, "rules", rules);
    }
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_status_path);
    FILE *f = fopen(tmp, "w");
    if (f) {
        fputs(json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN), f);
        if (fclose(f) == 0) rename(tmp, g_status_path);
        else unlink(tmp);
    }
    json_object_put(o);
}

static void write_status(void)
{
    mql_status_t s;
    spn_status_t p;
    memset(&s, 0, sizeof(s));
    memset(&p, 0, sizeof(p));
    if (g_json) mql_status(g_json, &s);
    if (g_spb) { spn_status(g_spb, &p); s = p.link; }
    int64_t wall = clock_ms(CLOCK_REALTIME);
    if (g_sparkplug) status_pool_spb(&p);
    else status_pool_json(&s, wall);
    status_file(&s, &p, wall);
}

/* ---- service ---------------------------------------------------------------- */

static void log_status_changes(void)
{
    mql_status_t s;
    if (g_json) {
        mql_status(g_json, &s);
    } else {
        spn_status_t p;
        spn_status(g_spb, &p);
        s = p.link;
    }
    if (s.dropped > g_last.dropped)
        fprintf(stderr, "[%s] %llu buffered messages dropped so far\n", g_sparkplug ? "SPB" : "MQTT", (unsigned long long)s.dropped);
    g_last = s;
}

static const char OFFLINE[] = "{\"online\":false}";

static bool start_json(void)
{
    mqc_base_topic(&g_cfg, g_base, sizeof(g_base));
    memset(g_rules, 0, sizeof(g_rules));
    for (uint32_t i = 0; i < g_cfg.n_rules; i++) {
        g_rules[i].cfg = &g_cfg.rules[i];
        mqc_rule_topic(&g_cfg, &g_cfg.rules[i], g_rules[i].topic, sizeof(g_rules[i].topic));
    }
    resolve_all();
    snprintf(g_status_topic, sizeof(g_status_topic), "%s/status", g_base);
    snprintf(g_meta_topic, sizeof(g_meta_topic), "%s/meta", g_base);
    mql_opts_t o = { .name = "MQTT", .client_id = g_client_id, .qos = g_cfg.qos,
                     .will_topic = g_status_topic, .will = OFFLINE, .will_len = sizeof(OFFLINE) - 1,
                     .will_qos = 1, .will_retain = true };
    g_json = mql_start(&g_cfg, &o);
    if (!g_json) return false;
    publish_meta();
    fprintf(stderr, "[MQTT] publishing to %s:%u as %s, base topic %s, %u rules\n",
            g_cfg.host, g_cfg.port, g_client_id, g_base, g_cfg.n_rules);
    return true;
}

static void init(void)
{
    const char *who = g_sparkplug ? "SPB" : "MQTT";
    g_cfg_err[0] = 0;
    if ((g_sparkplug ? mqc_spb_load : mqc_load)(g_config_path, &g_cfg, g_cfg_err, sizeof(g_cfg_err)) != 0)
        fprintf(stderr, "[%s] settings not usable, staying off: %s\n", who, g_cfg_err);
    if (!g_cfg.enabled) {
        fprintf(stderr, "[%s] %s is off\n", who, g_sparkplug ? "Sparkplug B" : "JSON publishing");
        write_status();
        return;
    }
    mqc_client_id(&g_cfg, g_client_id, sizeof(g_client_id));
    if (g_sparkplug) g_spb = spn_start(&g_cfg, MQC_SPB_BDSEQ_FILE);
    g_on = g_sparkplug ? g_spb != NULL : start_json();
    if (!g_on) fprintf(stderr, "[%s] cannot start the link\n", who);
    write_status();
}

static void tick(void)
{
    if (++g_ticks % STATUS_EVERY == 0) write_status();
    if (!g_on) return;
    int64_t wall = clock_ms(CLOCK_REALTIME), mono = clock_ms(CLOCK_MONOTONIC);
    if (g_spb) {
        spn_tick(g_spb, wall, mono);
    } else {
        if (mqs_generation() != g_gen) {             /* tag table republished */
            resolve_all();
            publish_meta();
        }
        if (mql_take_connect(g_json)) json_connected();
        for (uint32_t i = 0; i < g_cfg.n_rules; i++)
            if (g_rules[i].cfg->enabled) sample_rule(&g_rules[i], wall, mono);
        mql_pump(g_json);
    }
    log_status_changes();
}

static void deinit(void)
{
    if (mdcu_pool_is_open()) {                    /* stopped: flags no longer valid */
        (void)mdcu_set_u32(g_sparkplug ? MDCU_SYS_SPB_ALIVE_SEC : MDCU_SYS_MQT_ALIVE_SEC, 0);
        (void)mdcu_set_u16(g_sparkplug ? MDCU_SYS_SPB_FLAGS : MDCU_SYS_MQT_FLAGS, 0);
    }
    unlink(g_status_path);
    if (!g_on) return;
    if (g_json) mql_stop(g_json, g_status_topic, OFFLINE, sizeof(OFFLINE) - 1, true);
    g_json = NULL;
    spn_stop(g_spb);
    g_spb = NULL;
    free(g_meta);
    g_meta = NULL;
    for (uint32_t i = 0; i < g_cfg.n_rules; i++)
        if (g_rules[i].held_cause) json_object_put(g_rules[i].held_cause);
    g_on = false;
}

/* ---- step-0 check: one message, then exit ------------------------------------------ */
static int g_acked;
static int g_conn_rc = -1;

static void on_connect(struct mosquitto *m, void *ud, int rc)
{
    (void)m; (void)ud;
    g_conn_rc = rc;
}

static void on_publish(struct mosquitto *m, void *ud, int mid)
{
    (void)m; (void)ud; (void)mid;
    g_acked = 1;
}

static int hello(const char *host, int port, const char *base)
{
    char id[64], topic[160], payload[160];
    snprintf(id, sizeof(id), "flexidon-hello-%d", (int)getpid());
    snprintf(topic, sizeof(topic), "%s/status", base);
    snprintf(payload, sizeof(payload),
             "{\"online\":true,\"skeleton\":true,\"fw\":\"%s\",\"ts\":%lld}",
             MQTT_PUBLISHER_VERSION, (long long)time(NULL) * 1000);

    struct mosquitto *m = mosquitto_new(id, true, NULL);
    if (!m) { fprintf(stderr, "[MQTT] out of memory\n"); return 1; }
    mosquitto_connect_callback_set(m, on_connect);
    mosquitto_publish_callback_set(m, on_publish);

    int rc = mosquitto_connect(m, host, port, 30);
    if (rc != MOSQ_ERR_SUCCESS) {
        fprintf(stderr, "[MQTT] cannot reach %s:%d: %s\n", host, port,
                rc == MOSQ_ERR_ERRNO ? strerror(errno) : mosquitto_strerror(rc));
        mosquitto_destroy(m);
        return 1;
    }
    int result = 1;
    for (int i = 0; i < 50 && g_conn_rc < 0; i++) mosquitto_loop(m, 100, 1);    /* CONNACK, 5 s */
    if (g_conn_rc != 0) {
        fprintf(stderr, "[MQTT] broker refused: %s\n",
                g_conn_rc < 0 ? "no answer" : mosquitto_connack_string(g_conn_rc));
        goto out;
    }
    rc = mosquitto_publish(m, NULL, topic, (int)strlen(payload), payload, 1, true);
    if (rc != MOSQ_ERR_SUCCESS) {
        fprintf(stderr, "[MQTT] publish failed: %s\n", mosquitto_strerror(rc));
        goto out;
    }
    for (int i = 0; i < 50 && !g_acked; i++) mosquitto_loop(m, 100, 1);          /* PUBACK, 5 s */
    if (!g_acked) { fprintf(stderr, "[MQTT] no acknowledgement from the broker\n"); goto out; }
    printf("[MQTT] published %s to %s:%d: %s\n", topic, host, port, payload);
    result = 0;
out:
    mosquitto_disconnect(m);
    mosquitto_destroy(m);
    return result;
}

int main(int argc, char **argv)
{
    int maj, min, rev;
    mosquitto_lib_version(&maj, &min, &rev);
    if (argc >= 2 && !strcmp(argv[1], "--version")) {
        printf("mqtt-publisher %s, libmosquitto %d.%d.%d\n", MQTT_PUBLISHER_VERSION, maj, min, rev);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "--hello")) {
        int port = argc >= 4 ? atoi(argv[3]) : 1883;
        const char *base = argc >= 5 ? argv[4] : "flexidon/hello";
        if (port < 1 || port > 65535) { fprintf(stderr, "bad port\n"); return 2; }
        mosquitto_lib_init();
        int r = hello(argv[2], port, base);
        mosquitto_lib_cleanup();
        return r;
    }
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--sparkplug")) g_sparkplug = true;
        else if (i + 1 < argc && !strcmp(argv[i], "--config")) g_config_path = argv[++i];
        else if (i + 1 < argc && !strcmp(argv[i], "--status")) g_status_path = argv[++i];
        else {
            fprintf(stderr, "usage: %s [--sparkplug] [--config FILE] [--status FILE] | --version | --hello HOST [PORT] [BASE]\n",
                    argv[0]);
            return 2;
        }
    }
    if (!g_config_path) g_config_path = g_sparkplug ? MQC_SPB_CONFIG_FILE : MQC_CONFIG_FILE;
    if (!g_status_path) g_status_path = g_sparkplug ? SPB_STATUS_FILE : MQTT_STATUS_FILE;
    const driver_t drv = { g_sparkplug ? "SPB" : "MQTT", init, tick, deinit, TICK_MS };
    return driver_main(&drv);
}
