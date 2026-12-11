/* MQTT publisher settings: parse, check, write back (design 03 §5, §6). */
#include "mqtt_config.h"

#include <json-c/json.h>

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MQC_MAC_FILE                       /* the test uses its own */
#define MQC_MAC_FILE "/sys/class/net/eth0/address"
#endif

/* ---- small checks --------------------------------------------------------- */

static int fail(char *err, size_t n, const char *field, const char *fmt, ...)
{
    char why[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof(why), fmt, ap);
    va_end(ap);
    if (err && n) snprintf(err, n, "%s: %s", field, why);
    return -1;
}

/* Every char in lo..hi, length 1..max (0 allowed when may_be_empty). */
static bool chars_ok(const char *s, size_t max, bool may_be_empty, int lo, int hi)
{
    size_t n = strlen(s);
    if (n > max || (n == 0 && !may_be_empty)) return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < lo || (unsigned char)s[i] > hi) return false;
    return true;
}

/* 'a-z 0-9 _' words separated by single dots (same rule as mdcu_tag.c). */
static bool tag_id_ok(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= MQC_TAG_LEN) return false;
    for (const char *p = s; *p; p++) {
        if (*p == '.') {
            if (p == s || p[1] == '.' || p[1] == '\0') return false;
        } else if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) {
            return false;
        }
    }
    return true;
}

/* "meter1.*" or an exact tag id. */
static bool tag_item_ok(const char *s)
{
    size_t n = strlen(s);
    if (n >= 3 && s[n - 2] == '.' && s[n - 1] == '*') {
        char g[MQC_TAG_LEN];
        if (n - 2 >= sizeof(g)) return false;
        memcpy(g, s, n - 2);
        g[n - 2] = '\0';
        return tag_id_ok(g);
    }
    return tag_id_ok(s);
}

/* Topic levels: printable, no spaces, no wildcards, no empty level, not $... */
static bool topic_ok(const char *s, bool may_be_empty)
{
    size_t n = strlen(s);
    if (n == 0) return may_be_empty;
    if (n >= MQC_TOPIC_LEN || s[0] == '/' || s[n - 1] == '/' || s[0] == '$') return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x21 || ch > 0x7E || ch == '+' || ch == '#') return false;
        if (ch == '/' && s[i + 1] == '/') return false;
    }
    return true;
}

static bool rule_name_ok(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= MQC_NAME_LEN) return false;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_' || s[i] == '-'))
            return false;
    return true;
}

/* ---- typed getters: absent = default, wrong type = error -------------------- */

static int get_bool(struct json_object *o, const char *key, bool def, bool *out,
                    const char *path, char *err, size_t en)
{
    struct json_object *v;
    char f[96];
    *out = def;
    if (!json_object_object_get_ex(o, key, &v) || json_object_is_type(v, json_type_null)) return 0;
    snprintf(f, sizeof(f), "%s%s", path, key);
    if (!json_object_is_type(v, json_type_boolean)) return fail(err, en, f, "must be true or false");
    *out = json_object_get_boolean(v);
    return 0;
}

static int get_int(struct json_object *o, const char *key, long long def, long long lo, long long hi,
                   long long *out, const char *path, char *err, size_t en)
{
    struct json_object *v;
    char f[96];
    *out = def;
    if (!json_object_object_get_ex(o, key, &v) || json_object_is_type(v, json_type_null)) return 0;
    snprintf(f, sizeof(f), "%s%s", path, key);
    if (!json_object_is_type(v, json_type_int)) return fail(err, en, f, "must be a whole number");
    long long x = json_object_get_int64(v);
    if (x < lo || x > hi) return fail(err, en, f, "must be %lld to %lld", lo, hi);
    *out = x;
    return 0;
}

static int get_num(struct json_object *o, const char *key, bool required, double def, double *out,
                   const char *path, char *err, size_t en)
{
    struct json_object *v;
    char f[96];
    *out = def;
    snprintf(f, sizeof(f), "%s%s", path, key);
    if (!json_object_object_get_ex(o, key, &v) || json_object_is_type(v, json_type_null))
        return required ? fail(err, en, f, "is required") : 0;
    if (!json_object_is_type(v, json_type_int) && !json_object_is_type(v, json_type_double))
        return fail(err, en, f, "must be a number");
    double x = json_object_get_double(v);
    if (!isfinite(x) || fabs(x) > 1e15) return fail(err, en, f, "must be a finite number");
    *out = x;
    return 0;
}

/* String into out (size n). Absent = def. Longer than n-1 is an error. */
static int get_str(struct json_object *o, const char *key, const char *def, char *out, size_t n,
                   const char *path, char *err, size_t en)
{
    struct json_object *v;
    char f[96];
    snprintf(out, n, "%s", def);
    if (!json_object_object_get_ex(o, key, &v) || json_object_is_type(v, json_type_null)) return 0;
    snprintf(f, sizeof(f), "%s%s", path, key);
    if (!json_object_is_type(v, json_type_string)) return fail(err, en, f, "must be text");
    const char *s = json_object_get_string(v);
    if (strlen(s) >= n) return fail(err, en, f, "is longer than %zu characters", n - 1);
    snprintf(out, n, "%s", s);
    return 0;
}

/* ---- names ---------------------------------------------------------------- */

static const char *const METHOD_NAMES[] = { "periodic", "bit", "leave_range", "enter_range" };
static const char *const TYPE_NAMES[] = { "u16", "i16", "u32", "i32", "f32" };

const char *mqc_method_name(mqc_method_t m)
{
    return (unsigned)m < 4 ? METHOD_NAMES[m] : "?";
}

const char *mqc_edge_name(mqc_edge_t e)
{
    return e == MQC_EDGE_RISING ? "rising" : e == MQC_EDGE_FALLING ? "falling" : e == MQC_EDGE_BOTH ? "both" : "?";
}

const char *mqc_regtype_name(mqc_regtype_t t)
{
    return (unsigned)t < 5 ? TYPE_NAMES[t] : "?";
}

int mqc_regtype_words(mqc_regtype_t t)
{
    return t == MQC_T_U32 || t == MQC_T_I32 || t == MQC_T_F32 ? 2 : 1;
}

/* ---- parsing ---------------------------------------------------------------- */

static void rule_defaults(mqc_rule_t *r)
{
    memset(r, 0, sizeof(*r));
    r->enabled = true;
    r->method = MQC_PERIODIC;
    r->period_s = MQC_DEFAULT_PERIOD_S;
    r->align = true;
    r->trigger.reg = r->control.reg = -1;
    r->trigger.bit = r->control.bit = -1;
    r->edge = MQC_EDGE_RISING;
}

void mqc_defaults(mqc_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->port = 1883;
    c->keepalive_s = 30;
    c->qos = 1;
    c->tls_verify = true;
    c->json_enabled = true;
    snprintf(c->spb.group_id, sizeof(c->spb.group_id), "%s", MQC_SPB_DEFAULT_GROUP);
    c->spb.min_interval_ms = MQC_SPB_MIN_INTERVAL_MS;
}

/* Sparkplug ids: printable, no spaces, no / + # (they are topic levels). */
static bool spb_id_ok(const char *s, bool may_be_empty)
{
    return chars_ok(s, MQC_SPB_ID_LEN - 1, may_be_empty, 0x21, 0x7E) && !strpbrk(s, "/+#");
}

static int parse_spb(struct json_object *o, mqc_config_t *c, char *err, size_t en)
{
    struct json_object *v;
    long long x;
    const char *P = "sparkplug.";
    if (get_bool(o, "enabled", false, &c->spb.enabled, P, err, en)) return -1;
    if (get_str(o, "clientId", "", c->spb.client_id, sizeof(c->spb.client_id), P, err, en)) return -1;
    if (!chars_ok(c->spb.client_id, MQC_ID_LEN - 1, true, 0x21, 0x7E))
        return fail(err, en, "sparkplug.clientId", "printable characters, no spaces");
    if (get_str(o, "groupId", MQC_SPB_DEFAULT_GROUP, c->spb.group_id, sizeof(c->spb.group_id), P, err, en)) return -1;
    if (!spb_id_ok(c->spb.group_id, false))
        return fail(err, en, "sparkplug.groupId", "1 to 64 printable characters, no spaces, / + or #");
    if (get_str(o, "edgeNodeId", "", c->spb.edge_node_id, sizeof(c->spb.edge_node_id), P, err, en)) return -1;
    if (!spb_id_ok(c->spb.edge_node_id, true))
        return fail(err, en, "sparkplug.edgeNodeId", "up to 64 printable characters, no spaces, / + or #");
    if (get_str(o, "primaryHostId", "", c->spb.primary_host_id, sizeof(c->spb.primary_host_id), P, err, en)) return -1;
    if (!spb_id_ok(c->spb.primary_host_id, true))
        return fail(err, en, "sparkplug.primaryHostId", "up to 64 printable characters, no spaces, / + or #");
    if (get_int(o, "minIntervalMs", MQC_SPB_MIN_INTERVAL_MS, 100, 60000, &x, P, err, en)) return -1;
    c->spb.min_interval_ms = (uint32_t)x;

    if (json_object_object_get_ex(o, "groups", &v) && !json_object_is_type(v, json_type_null)) {
        if (!json_object_is_type(v, json_type_array)) return fail(err, en, "sparkplug.groups", "must be a list");
        size_t n = json_object_array_length(v);
        if (n > MQC_SPB_MAX_GROUPS) return fail(err, en, "sparkplug.groups", "at most %d groups", MQC_SPB_MAX_GROUPS);
        c->spb.has_groups = true;
        for (size_t i = 0; i < n; i++) {
            struct json_object *g = json_object_array_get_idx(v, i);
            char f[48];
            snprintf(f, sizeof(f), "sparkplug.groups[%zu]", i);
            const char *s = json_object_is_type(g, json_type_string) ? json_object_get_string(g) : NULL;
            if (!s || !tag_id_ok(s) || strchr(s, '.')) return fail(err, en, f, "a tag group name, e.g. \"meter1\"");
            for (uint32_t k = 0; k < c->spb.n_groups; k++)
                if (!strcmp(c->spb.groups[k], s)) return fail(err, en, f, "\"%s\" is listed twice", s);
            snprintf(c->spb.groups[c->spb.n_groups++], MQC_TAG_LEN, "%s", s);
        }
    }
    if (json_object_object_get_ex(o, "deadbands", &v) && !json_object_is_type(v, json_type_null)) {
        if (!json_object_is_type(v, json_type_object)) return fail(err, en, "sparkplug.deadbands", "must be an object");
        json_object_object_foreach(v, key, val) {
            char f[MQC_TAG_LEN + 32];
            snprintf(f, sizeof(f), "sparkplug.deadbands.%s", key);
            if (!tag_id_ok(key)) return fail(err, en, "sparkplug.deadbands", "\"%.64s\" is not a tag id", key);
            if (c->spb.n_deadbands >= MQC_SPB_MAX_DEADBANDS)
                return fail(err, en, "sparkplug.deadbands", "at most %d", MQC_SPB_MAX_DEADBANDS);
            if (!json_object_is_type(val, json_type_int) && !json_object_is_type(val, json_type_double))
                return fail(err, en, f, "must be a number");
            double d = json_object_get_double(val);
            if (!isfinite(d) || d < 0 || d > 1e15) return fail(err, en, f, "must be 0 or more");
            snprintf(c->spb.deadbands[c->spb.n_deadbands].tag, MQC_TAG_LEN, "%s", key);
            c->spb.deadbands[c->spb.n_deadbands++].value = d;
        }
    }
    return 0;
}

/* "trigger" (bit allowed) or "control" (type allowed). */
static int parse_ref(struct json_object *r, const char *key, bool is_trigger, mqc_ref_t *out,
                     const char *path, char *err, size_t en)
{
    struct json_object *o, *v;
    char f[96], p[112];
    long long x;
    snprintf(f, sizeof(f), "%s%s", path, key);
    snprintf(p, sizeof(p), "%s.", f);
    out->tag[0] = '\0';
    out->reg = -1;
    out->bit = -1;
    out->type = MQC_T_U16;
    if (!json_object_object_get_ex(r, key, &o) || !json_object_is_type(o, json_type_object))
        return fail(err, en, f, "is required: { \"tag\": ... } or { \"register\": ... }");
    bool has_tag = json_object_object_get_ex(o, "tag", &v) && !json_object_is_type(v, json_type_null);
    bool has_reg = json_object_object_get_ex(o, "register", &v) && !json_object_is_type(v, json_type_null);
    if (has_tag == has_reg) return fail(err, en, f, "needs either \"tag\" or \"register\"");
    if (has_tag) {
        if (get_str(o, "tag", "", out->tag, sizeof(out->tag), p, err, en)) return -1;
        if (!tag_id_ok(out->tag)) return fail(err, en, f, "\"%s\" is not a tag name", out->tag);
    } else {
        if (get_int(o, "register", 0, 0, MQC_POOL_REGS - 1, &x, p, err, en)) return -1;
        out->reg = (int32_t)x;
    }
    bool has_bit = json_object_object_get_ex(o, "bit", &v) && !json_object_is_type(v, json_type_null);
    if (has_bit && !is_trigger) return fail(err, en, f, "a control value cannot be a bit");
    if (has_bit) {
        if (get_int(o, "bit", 0, 0, has_tag ? 31 : 15, &x, p, err, en)) return -1;
        out->bit = (int8_t)x;
    }
    if (json_object_object_get_ex(o, "type", &v) && !json_object_is_type(v, json_type_null)) {
        char t[8];
        if (!has_reg || is_trigger) return fail(err, en, f, "\"type\" is only for a register control value");
        if (get_str(o, "type", "", t, sizeof(t), p, err, en)) return -1;
        int i;
        for (i = 0; i < 5 && strcmp(t, TYPE_NAMES[i]); i++) {}
        if (i == 5) return fail(err, en, f, "type must be u16, i16, u32, i32 or f32");
        out->type = (mqc_regtype_t)i;
        if (out->reg + mqc_regtype_words(out->type) > (int32_t)MQC_POOL_REGS)
            return fail(err, en, f, "runs past the last register");
    }
    return 0;
}

static int parse_data(struct json_object *r, mqc_rule_t *rule, const char *path, char *err, size_t en)
{
    struct json_object *d, *a;
    char f[96];
    snprintf(f, sizeof(f), "%sdata", path);
    if (!json_object_object_get_ex(r, "data", &d) || !json_object_is_type(d, json_type_object))
        return fail(err, en, f, "is required: { \"tags\": [...], \"registers\": [...] }");
    if (json_object_object_get_ex(d, "tags", &a) && !json_object_is_type(a, json_type_null)) {
        if (!json_object_is_type(a, json_type_array)) return fail(err, en, f, "tags must be a list");
        size_t n = json_object_array_length(a);
        if (n > MQC_MAX_TAG_ITEMS) return fail(err, en, f, "at most %d tag items", MQC_MAX_TAG_ITEMS);
        for (size_t i = 0; i < n; i++) {
            struct json_object *s = json_object_array_get_idx(a, i);
            char g[128];
            snprintf(g, sizeof(g), "%s.tags[%zu]", f, i);
            if (!json_object_is_type(s, json_type_string) || strlen(json_object_get_string(s)) >= MQC_TAG_LEN ||
                !tag_item_ok(json_object_get_string(s)))
                return fail(err, en, g, "must be a tag name or \"group.*\"");
            for (uint32_t k = 0; k < rule->n_tags; k++)
                if (!strcmp(rule->tags[k], json_object_get_string(s))) return fail(err, en, g, "is listed twice");
            snprintf(rule->tags[rule->n_tags++], MQC_TAG_LEN, "%s", json_object_get_string(s));
        }
    }
    uint32_t total = 0;
    if (json_object_object_get_ex(d, "registers", &a) && !json_object_is_type(a, json_type_null)) {
        if (!json_object_is_type(a, json_type_array)) return fail(err, en, f, "registers must be a list");
        size_t n = json_object_array_length(a);
        if (n > MQC_MAX_RANGES) return fail(err, en, f, "at most %d register ranges", MQC_MAX_RANGES);
        for (size_t i = 0; i < n; i++) {
            struct json_object *o = json_object_array_get_idx(a, i);
            char g[128];
            long long start, count;
            snprintf(g, sizeof(g), "%s.registers[%zu].", f, i);
            if (!json_object_is_type(o, json_type_object))
                return fail(err, en, g, "must be { \"start\": n, \"count\": n }");
            if (!json_object_object_get_ex(o, "start", NULL)) return fail(err, en, g, "start is required");
            if (get_int(o, "start", 0, 0, MQC_POOL_REGS - 1, &start, g, err, en)) return -1;
            if (get_int(o, "count", 1, 1, MQC_MAX_REGS, &count, g, err, en)) return -1;
            if (start + count > MQC_POOL_REGS) return fail(err, en, g, "runs past the last register");
            total += (uint32_t)count;
            rule->ranges[rule->n_ranges].start = (uint16_t)start;
            rule->ranges[rule->n_ranges++].count = (uint16_t)count;
        }
    }
    if (total > MQC_MAX_REGS) return fail(err, en, f, "at most %d registers per rule", MQC_MAX_REGS);
    if (rule->n_tags == 0 && rule->n_ranges == 0) return fail(err, en, f, "needs at least one tag or register");
    return 0;
}

static int parse_rule(struct json_object *r, mqc_rule_t *rule, const char *path, char *err, size_t en)
{
    char f[96], m[16];
    long long x;
    rule_defaults(rule);
    if (!json_object_is_type(r, json_type_object)) return fail(err, en, path, "must be an object");
    snprintf(f, sizeof(f), "%sname", path);
    if (get_str(r, "name", "", rule->name, sizeof(rule->name), path, err, en)) return -1;
    if (!rule_name_ok(rule->name)) return fail(err, en, f, "1 to 32 of a-z 0-9 _ -");
    if (get_bool(r, "enabled", true, &rule->enabled, path, err, en)) return -1;
    snprintf(f, sizeof(f), "%stopic", path);
    if (get_str(r, "topic", "", rule->topic, sizeof(rule->topic), path, err, en)) return -1;
    if (!topic_ok(rule->topic, true)) return fail(err, en, f, "no spaces, + or #, no empty level, no / at either end");
    if (!strcmp(rule->topic, "status") || !strcmp(rule->topic, "meta"))
        return fail(err, en, f, "\"%s\" is used by the publisher itself", rule->topic);

    snprintf(f, sizeof(f), "%smethod", path);
    if (get_str(r, "method", "", m, sizeof(m), path, err, en)) return -1;
    int i;
    for (i = 0; i < 4 && strcmp(m, METHOD_NAMES[i]); i++) {}
    if (i == 4) return fail(err, en, f, "must be periodic, bit, leave_range or enter_range");
    rule->method = (mqc_method_t)i;

    switch (rule->method) {
    case MQC_PERIODIC:
        if (get_int(r, "periodSec", MQC_DEFAULT_PERIOD_S, MQC_PERIOD_MIN_S, MQC_PERIOD_MAX_S, &x, path, err, en))
            return -1;
        rule->period_s = (uint32_t)x;
        if (get_bool(r, "align", true, &rule->align, path, err, en)) return -1;
        break;
    case MQC_BIT: {
        char e[12];
        if (parse_ref(r, "trigger", true, &rule->trigger, path, err, en)) return -1;
        snprintf(f, sizeof(f), "%sedge", path);
        if (get_str(r, "edge", "rising", e, sizeof(e), path, err, en)) return -1;
        if (!strcmp(e, "rising")) rule->edge = MQC_EDGE_RISING;
        else if (!strcmp(e, "falling")) rule->edge = MQC_EDGE_FALLING;
        else if (!strcmp(e, "both")) rule->edge = MQC_EDGE_BOTH;
        else return fail(err, en, f, "must be rising, falling or both");
        break;
    }
    case MQC_LEAVE_RANGE:
    case MQC_ENTER_RANGE:
        if (parse_ref(r, "control", false, &rule->control, path, err, en)) return -1;
        if (get_num(r, "low", true, 0, &rule->low, path, err, en)) return -1;
        if (get_num(r, "high", true, 0, &rule->high, path, err, en)) return -1;
        if (get_num(r, "hysteresis", false, 0, &rule->hysteresis, path, err, en)) return -1;
        snprintf(f, sizeof(f), "%slow", path);
        if (!(rule->low < rule->high)) return fail(err, en, f, "must be below high");
        snprintf(f, sizeof(f), "%shysteresis", path);
        if (rule->hysteresis < 0) return fail(err, en, f, "cannot be negative");
        if (rule->low + rule->hysteresis > rule->high - rule->hysteresis)
            return fail(err, en, f, "at most half of high - low (%g)", (rule->high - rule->low) / 2);
        break;
    }
    return parse_data(r, rule, path, err, en);
}

int mqc_parse(struct json_object *doc, mqc_config_t *c, char *err, size_t en)
{
    struct json_object *tls, *rules, *js, *spb;
    long long x;
    mqc_defaults(c);
    if (err && en) err[0] = '\0';
    if (!doc || !json_object_is_type(doc, json_type_object)) return fail(err, en, "document", "must be a JSON object");

    if (get_bool(doc, "enabled", false, &c->enabled, "", err, en)) return -1;
    if (json_object_object_get_ex(doc, "tls", &tls) && !json_object_is_type(tls, json_type_null)) {
        if (!json_object_is_type(tls, json_type_object)) return fail(err, en, "tls", "must be an object");
        if (get_bool(tls, "enabled", false, &c->tls, "tls.", err, en)) return -1;
        if (get_bool(tls, "verifyServer", true, &c->tls_verify, "tls.", err, en)) return -1;
    }
    if (json_object_object_get_ex(doc, "json", &js) && !json_object_is_type(js, json_type_null)) {
        if (!json_object_is_type(js, json_type_object)) return fail(err, en, "json", "must be an object");
        if (get_bool(js, "enabled", true, &c->json_enabled, "json.", err, en)) return -1;
    }
    if (json_object_object_get_ex(doc, "sparkplug", &spb) && !json_object_is_type(spb, json_type_null)) {
        if (!json_object_is_type(spb, json_type_object)) return fail(err, en, "sparkplug", "must be an object");
        if (parse_spb(spb, c, err, en)) return -1;
    }
    if (get_str(doc, "host", "", c->host, sizeof(c->host), "", err, en)) return -1;
    if (!chars_ok(c->host, MQC_HOST_LEN - 1, true, 0x21, 0x7E) || strpbrk(c->host, "/@#?"))
        return fail(err, en, "host", "a name or an address, no spaces");
    if (get_int(doc, "port", c->tls ? 8883 : 1883, 1, 65535, &x, "", err, en)) return -1;
    c->port = (uint16_t)x;
    if (get_str(doc, "clientId", "", c->client_id, sizeof(c->client_id), "", err, en)) return -1;
    if (!chars_ok(c->client_id, MQC_ID_LEN - 1, true, 0x21, 0x7E))
        return fail(err, en, "clientId", "printable characters, no spaces");
    if (get_str(doc, "username", "", c->username, sizeof(c->username), "", err, en)) return -1;
    if (!chars_ok(c->username, MQC_USER_LEN - 1, true, 0x20, 0x7E))
        return fail(err, en, "username", "printable characters only");
    if (get_str(doc, "password", "", c->password, sizeof(c->password), "", err, en)) return -1;
    if (!chars_ok(c->password, MQC_PASS_LEN - 1, true, 0x20, 0x7E))
        return fail(err, en, "password", "printable characters only");
    c->password_set = c->password[0] != '\0';
    if (get_int(doc, "keepAliveSec", 30, 5, 600, &x, "", err, en)) return -1;
    c->keepalive_s = (uint16_t)x;
    if (get_int(doc, "qos", 1, 0, 1, &x, "", err, en)) return -1;
    c->qos = (uint8_t)x;
    if (get_str(doc, "baseTopic", "", c->base_topic, sizeof(c->base_topic), "", err, en)) return -1;
    if (!topic_ok(c->base_topic, true))
        return fail(err, en, "baseTopic", "no spaces, + or #, no empty level, no / at either end");

    if (json_object_object_get_ex(doc, "rules", &rules) && !json_object_is_type(rules, json_type_null)) {
        if (!json_object_is_type(rules, json_type_array)) return fail(err, en, "rules", "must be a list");
        size_t n = json_object_array_length(rules);
        if (n > MQC_MAX_RULES) return fail(err, en, "rules", "at most %d rules", MQC_MAX_RULES);
        for (size_t i = 0; i < n; i++) {
            char path[32], f[48];
            snprintf(path, sizeof(path), "rules[%zu].", i);
            if (parse_rule(json_object_array_get_idx(rules, i), &c->rules[i], path, err, en)) return -1;
            c->n_rules = (uint32_t)i + 1;
            for (size_t k = 0; k < i; k++) {
                char a[MQC_TOPIC_LEN + 8], b[MQC_TOPIC_LEN + 8];
                if (!strcmp(c->rules[k].name, c->rules[i].name)) {
                    snprintf(f, sizeof(f), "rules[%zu].name", i);
                    return fail(err, en, f, "\"%s\" is used twice", c->rules[i].name);
                }
                snprintf(a, sizeof(a), c->rules[k].topic[0] ? "%s" : "data/%s",
                         c->rules[k].topic[0] ? c->rules[k].topic : c->rules[k].name);
                snprintf(b, sizeof(b), c->rules[i].topic[0] ? "%s" : "data/%s",
                         c->rules[i].topic[0] ? c->rules[i].topic : c->rules[i].name);
                if (!strcmp(a, b)) {
                    snprintf(f, sizeof(f), "rules[%zu].topic", i);
                    return fail(err, en, f, "\"%s\" is also used by rule %s", b, c->rules[k].name);
                }
            }
        }
    }
    if (c->enabled && !c->host[0]) return fail(err, en, "host", "is required when MQTT is on");
    if (c->enabled && !c->json_enabled && !c->spb.enabled)
        return fail(err, en, "json.enabled", "JSON or Sparkplug B must be on when MQTT is on");
    if (c->spb.enabled) {
        char a[MQC_ID_LEN], b[MQC_ID_LEN + 8];
        mqc_client_id(c, a, sizeof(a));
        mqc_spb_client_id(c, b, sizeof(b));
        if (!strcmp(a, b)) return fail(err, en, "sparkplug.clientId", "must differ from clientId (the broker would drop one)");
        mqc_spb_edge_node_id(c, b, sizeof(b));
        if (!spb_id_ok(b, false))
            return fail(err, en, "sparkplug.edgeNodeId", "needed: the client id \"%s\" has / + or #", b);
    }
    if (c->enabled && c->json_enabled && c->n_rules == 0)
        return fail(err, en, "rules", "at least one rule when JSON publishing is on");
    return 0;
}

int mqc_load(const char *path, mqc_config_t *c, char *err, size_t en)
{
    mqc_defaults(c);
    if (err && en) err[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char *buf = malloc(256 * 1024 + 1);
    size_t n = buf ? fread(buf, 1, 256 * 1024, f) : 0;
    bool too_big = buf && n == 256 * 1024 && fgetc(f) != EOF;
    fclose(f);
    if (!buf) return fail(err, en, path, "out of memory");
    buf[n] = '\0';
    struct json_object *doc = too_big ? NULL : json_tokener_parse(buf);
    free(buf);
    if (!doc) {
        mqc_defaults(c);
        return fail(err, en, path, too_big ? "larger than 256 kB" : "not valid JSON");
    }
    int rc = mqc_parse(doc, c, err, en);
    json_object_put(doc);
    if (rc) {
        char why[256];
        snprintf(why, sizeof(why), "%s", err ? err : "");
        mqc_defaults(c);
        return fail(err, en, path, "%s", why);
    }
    return 0;
}

/* ---- back to JSON ------------------------------------------------------------ */

static struct json_object *ref_json(const mqc_ref_t *r, bool control)
{
    struct json_object *o = json_object_new_object();
    if (r->reg < 0) json_object_object_add(o, "tag", json_object_new_string(r->tag));
    else json_object_object_add(o, "register", json_object_new_int(r->reg));
    if (r->bit >= 0) json_object_object_add(o, "bit", json_object_new_int(r->bit));
    if (control && r->reg >= 0) json_object_object_add(o, "type", json_object_new_string(mqc_regtype_name(r->type)));
    return o;
}

struct json_object *mqc_to_json(const mqc_config_t *c, bool with_secret)
{
    struct json_object *o = json_object_new_object(), *tls = json_object_new_object(), *rules = json_object_new_array();
    json_object_object_add(o, "enabled", json_object_new_boolean(c->enabled));
    json_object_object_add(o, "host", json_object_new_string(c->host));
    json_object_object_add(o, "port", json_object_new_int(c->port));
    json_object_object_add(o, "clientId", json_object_new_string(c->client_id));
    json_object_object_add(o, "username", json_object_new_string(c->username));
    if (with_secret) json_object_object_add(o, "password", json_object_new_string(c->password));
    else json_object_object_add(o, "passwordSet", json_object_new_boolean(c->password_set));
    json_object_object_add(o, "keepAliveSec", json_object_new_int(c->keepalive_s));
    json_object_object_add(o, "qos", json_object_new_int(c->qos));
    json_object_object_add(o, "baseTopic", json_object_new_string(c->base_topic));
    json_object_object_add(tls, "enabled", json_object_new_boolean(c->tls));
    json_object_object_add(tls, "verifyServer", json_object_new_boolean(c->tls_verify));
    json_object_object_add(o, "tls", tls);
    struct json_object *js = json_object_new_object();
    json_object_object_add(js, "enabled", json_object_new_boolean(c->json_enabled));
    json_object_object_add(o, "json", js);
    struct json_object *sp = json_object_new_object(), *gs = json_object_new_array(), *db = json_object_new_object();
    json_object_object_add(sp, "enabled", json_object_new_boolean(c->spb.enabled));
    json_object_object_add(sp, "clientId", json_object_new_string(c->spb.client_id));
    json_object_object_add(sp, "groupId", json_object_new_string(c->spb.group_id));
    json_object_object_add(sp, "edgeNodeId", json_object_new_string(c->spb.edge_node_id));
    json_object_object_add(sp, "primaryHostId", json_object_new_string(c->spb.primary_host_id));
    for (uint32_t i = 0; i < c->spb.n_groups; i++) json_object_array_add(gs, json_object_new_string(c->spb.groups[i]));
    if (c->spb.has_groups) json_object_object_add(sp, "groups", gs);
    else json_object_put(gs);
    json_object_object_add(sp, "minIntervalMs", json_object_new_int((int)c->spb.min_interval_ms));
    for (uint32_t i = 0; i < c->spb.n_deadbands; i++)
        json_object_object_add(db, c->spb.deadbands[i].tag, json_object_new_double(c->spb.deadbands[i].value));
    json_object_object_add(sp, "deadbands", db);
    json_object_object_add(o, "sparkplug", sp);
    for (uint32_t i = 0; i < c->n_rules; i++) {
        const mqc_rule_t *r = &c->rules[i];
        struct json_object *j = json_object_new_object(), *d = json_object_new_object();
        struct json_object *tags = json_object_new_array(), *regs = json_object_new_array();
        json_object_object_add(j, "name", json_object_new_string(r->name));
        json_object_object_add(j, "enabled", json_object_new_boolean(r->enabled));
        json_object_object_add(j, "topic", json_object_new_string(r->topic));
        json_object_object_add(j, "method", json_object_new_string(mqc_method_name(r->method)));
        if (r->method == MQC_PERIODIC) {
            json_object_object_add(j, "periodSec", json_object_new_int((int)r->period_s));
            json_object_object_add(j, "align", json_object_new_boolean(r->align));
        } else if (r->method == MQC_BIT) {
            json_object_object_add(j, "trigger", ref_json(&r->trigger, false));
            json_object_object_add(j, "edge", json_object_new_string(mqc_edge_name(r->edge)));
        } else {
            json_object_object_add(j, "control", ref_json(&r->control, true));
            json_object_object_add(j, "low", json_object_new_double(r->low));
            json_object_object_add(j, "high", json_object_new_double(r->high));
            json_object_object_add(j, "hysteresis", json_object_new_double(r->hysteresis));
        }
        for (uint32_t k = 0; k < r->n_tags; k++) json_object_array_add(tags, json_object_new_string(r->tags[k]));
        for (uint32_t k = 0; k < r->n_ranges; k++) {
            struct json_object *g = json_object_new_object();
            json_object_object_add(g, "start", json_object_new_int(r->ranges[k].start));
            json_object_object_add(g, "count", json_object_new_int(r->ranges[k].count));
            json_object_array_add(regs, g);
        }
        json_object_object_add(d, "tags", tags);
        json_object_object_add(d, "registers", regs);
        json_object_object_add(j, "data", d);
        json_object_array_add(rules, j);
    }
    json_object_object_add(o, "rules", rules);
    return o;
}

/* ---- defaults that depend on the device -------------------------------------- */

void mqc_default_client_id(char *out, size_t n)
{
    char mac[64] = "", hex[16];
    size_t k = 0;
    FILE *f = fopen(MQC_MAC_FILE, "r");
    if (f) {
        if (!fgets(mac, sizeof(mac), f)) mac[0] = '\0';
        fclose(f);
    }
    for (size_t i = 0; mac[i] && k < sizeof(hex) - 1; i++)
        if (isxdigit((unsigned char)mac[i])) hex[k++] = (char)tolower((unsigned char)mac[i]);
    hex[k] = '\0';
    if (k >= 6) snprintf(out, n, "flexidon-%s", hex + k - 6);
    else snprintf(out, n, "flexidon");
}

void mqc_client_id(const mqc_config_t *c, char *out, size_t n)
{
    if (c->client_id[0]) snprintf(out, n, "%s", c->client_id);
    else mqc_default_client_id(out, n);
}

void mqc_spb_client_id(const mqc_config_t *c, char *out, size_t n)
{
    char id[MQC_ID_LEN];
    if (c->spb.client_id[0]) { snprintf(out, n, "%s", c->spb.client_id); return; }
    mqc_client_id(c, id, sizeof(id));
    snprintf(out, n, "%s-spb", id);
}

void mqc_spb_edge_node_id(const mqc_config_t *c, char *out, size_t n)
{
    if (c->spb.edge_node_id[0]) snprintf(out, n, "%s", c->spb.edge_node_id);
    else mqc_client_id(c, out, n);
}

bool mqc_spb_group_on(const mqc_config_t *c, const char *group)
{
    if (!c->spb.has_groups) return strcmp(group, "mqtt") != 0;
    for (uint32_t i = 0; i < c->spb.n_groups; i++)
        if (!strcmp(c->spb.groups[i], group)) return true;
    return false;
}

double mqc_spb_deadband(const mqc_config_t *c, const char *tag_id)
{
    for (uint32_t i = 0; i < c->spb.n_deadbands; i++)
        if (!strcmp(c->spb.deadbands[i].tag, tag_id)) return c->spb.deadbands[i].value;
    return 0;
}

void mqc_base_topic(const mqc_config_t *c, char *out, size_t n)
{
    char id[MQC_ID_LEN];
    if (c->base_topic[0]) { snprintf(out, n, "%s", c->base_topic); return; }
    mqc_client_id(c, id, sizeof(id));
    snprintf(out, n, "flexidon/%s", id);
}

void mqc_rule_topic(const mqc_config_t *c, const mqc_rule_t *r, char *out, size_t n)
{
    char base[MQC_TOPIC_LEN + 80];
    mqc_base_topic(c, base, sizeof(base));
    if (r->topic[0]) snprintf(out, n, "%s/%s", base, r->topic);
    else snprintf(out, n, "%s/data/%s", base, r->name);
}

void mqc_default_rules(mqc_config_t *c, const char *const *groups, uint32_t n_groups)
{
    c->n_rules = 0;
    for (uint32_t i = 0; i < n_groups && c->n_rules < MQC_MAX_RULES; i++) {
        mqc_rule_t *r = &c->rules[c->n_rules];
        if (!tag_id_ok(groups[i]) || strlen(groups[i]) >= MQC_NAME_LEN || strlen(groups[i]) + 3 > MQC_TAG_LEN) continue;
        rule_defaults(r);
        snprintf(r->name, sizeof(r->name), "%s", groups[i]);
        for (char *p = r->name; *p; p++) if (*p == '.') *p = '_';
        bool dup = false;
        for (uint32_t k = 0; k < c->n_rules; k++) dup |= !strcmp(c->rules[k].name, r->name);
        if (dup) continue;
        snprintf(r->tags[0], MQC_TAG_LEN, "%s.*", groups[i]);
        r->n_tags = 1;
        c->n_rules++;
    }
}

bool mqc_tag_item_matches(const char *item, const char *tag_id)
{
    size_t n = strlen(item);
    if (n >= 2 && item[n - 2] == '.' && item[n - 1] == '*')
        return strncmp(tag_id, item, n - 1) == 0 && tag_id[n - 1] != '\0';   /* "meter1." prefix */
    return strcmp(item, tag_id) == 0;
}
