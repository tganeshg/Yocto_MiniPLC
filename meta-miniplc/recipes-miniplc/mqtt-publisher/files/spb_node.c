/* The FlexiDon as a Sparkplug B edge node, see spb_node.h and design 04. */
#define _GNU_SOURCE
#include "spb_node.h"
#include "spb_encode.h"
#include "mqtt_rules.h"
#include "mqtt_source.h"

#include <mdcu_tag.h>
#include <json-c/json.h>

#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SPN_MAX_DEV     64
#define REBIRTH_ALIAS   1           /* tag metrics count from 2 */
#define QUALITY_GOOD    192
#define QUALITY_BAD     0           /* stale too, until a host tells otherwise (§6) */
#define HDR             4           /* buffered DATA: session number in front (§7.4) */

typedef struct {
    char            name[MDCU_TAG_ID_LEN + 8];
    int             dev;            /* -1: node metric */
    mdcu_tag_ref_t  ref;
    uint16_t        elem;
    uint8_t         tt;             /* mdcu_tag_type_t */
    bool            scaled;
    uint32_t        dt;             /* SPB_* */
    uint64_t        alias;
    char            unit[MDCU_TAG_UNIT_LEN];
    char            doc[MDCU_TAG_LABEL_LEN];
    uint16_t        rules;          /* bit i: in enabled rule i */
    bool            due;            /* this tick: one of its rules fired */
    /* what the host has, or will have once the buffer is out */
    bool            have, null;
    int32_t         q;
    uint64_t        raw;
    double          value;
    char           *str;
} metric_t;

typedef struct {
    char    name[MDCU_TAG_ID_LEN];
} dev_t_;

/* A publish rule while running (design 04 §7.3). */
typedef struct {
    mqr_period_t period;            /* periodic */
    mqr_bit_t    bit;               /* trigger */
    mqr_range_t  range;             /* leave_range / enter_range */
    mqr_limit_t  limit;
    mqs_rule_t   src;               /* trigger or control tag */
    uint64_t     fired;             /* ticks it put tags into DATA */
    int64_t      last_wall;
} rule_rt_t;

struct spn {
    const mqc_config_t *c;
    mql_t       *l;
    char         group[MQC_SPB_ID_LEN], node[MQC_SPB_ID_LEN], client_id[MQC_ID_LEN + 8];
    char         t_nbirth[200], t_ndata[200], t_ndeath[200], t_ncmd[200], t_state[100], t_state22[100];
    char         bdseq_file[256];
    int          bdseq_last;                /* -1 = none yet */
    atomic_uint  bdseq;
    atomic_bool  rebirth_req, state_changed, host_online;
    bool         host_wanted;
    metric_t    *m;
    uint32_t     nm;
    dev_t_       dev[SPN_MAX_DEV];
    uint32_t     ndev;
    uint32_t     gen;
    uint64_t     sig;
    bool         built;
    uint32_t     session;                   /* births so far: older buffered DATA is historical */
    bool         born, need_birth;
    uint64_t     seq;
    int64_t      last_rebirth_mono;
    uint32_t     births, rebirths;
    uint64_t     data_sent;
    int64_t      last_birth_ms;
    spb_buf_t    buf, tmp;
    rule_rt_t    rt[MQC_MAX_RULES];
    uint16_t     due_rules;                 /* this tick: the rules that fired */
    uint16_t     sent_rules;                /* this tick: had a tag in DATA */
};

static int64_t now_ms(clockid_t c)
{
    struct timespec t;
    clock_gettime(c, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- bdSeq and the will (network thread) ------------------------------------------ */

static void bdseq_save(const char *path, unsigned v)
{
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) { fprintf(stderr, "[SPB] cannot write %s: %s\n", tmp, strerror(errno)); return; }
    fprintf(f, "%u\n", v);
    if (fclose(f) == 0) rename(tmp, path);
    else unlink(tmp);
}

static void ndeath_payload(spb_buf_t *w, unsigned bdseq)
{
    spb_metric_t m = { .name = SPB_BDSEQ, .datatype = SPB_UINT64, .v.u = bdseq };
    spb_buf_reset(w);
    spb_payload_timestamp(w, (uint64_t)now_ms(CLOCK_REALTIME));
    spb_payload_metric(w, &m);
}

static void before_connect(void *ud, mql_t *l)
{
    spn_t *n = ud;
    unsigned v = (unsigned)((n->bdseq_last + 1) & 255);
    n->bdseq_last = (int)v;
    bdseq_save(n->bdseq_file, v);
    atomic_store(&n->bdseq, v);
    spb_buf_t w;
    spb_buf_init(&w);
    ndeath_payload(&w, v);
    if (!w.oom) mql_set_will(l, n->t_ndeath, w.b, w.n, 1, false);
    spb_buf_free(&w);
}

/* ---- incoming: NCMD, STATE (network thread: flags only) ---------------------------- */

static void on_message(void *ud, const char *topic, const void *payload, size_t len)
{
    spn_t *n = ud;
    if (!strcmp(topic, n->t_ncmd)) {
        bool rb = false;
        char other[96];
        if (spb_parse_ncmd(payload, len, true, REBIRTH_ALIAS, &rb, other, sizeof(other)) != 0) {
            fprintf(stderr, "[SPB] NCMD of %zu bytes is not a Sparkplug payload; ignored\n", len);
            return;
        }
        if (other[0]) fprintf(stderr, "[SPB] NCMD %s ignored: only %s is obeyed\n", other, SPB_REBIRTH);
        if (rb) atomic_store(&n->rebirth_req, true);
        return;
    }
    bool online;
    if (!strcmp(topic, n->t_state)) {                  /* 3.0: {"online":true,"timestamp":...} */
        char *s = strndup(payload, len);
        struct json_object *d = s ? json_tokener_parse(s) : NULL, *v;
        free(s);
        if (!d || !json_object_object_get_ex(d, "online", &v) || !json_object_is_type(v, json_type_boolean)) {
            if (d) json_object_put(d);
            fprintf(stderr, "[SPB] STATE of %zu bytes not understood; ignored\n", len);
            return;
        }
        online = json_object_get_boolean(v);
        json_object_put(d);
    } else if (!strcmp(topic, n->t_state22)) {         /* 2.2: ONLINE / OFFLINE */
        online = len == 6 && !memcmp(payload, "ONLINE", 6);
    } else {
        return;
    }
    if (atomic_exchange(&n->host_online, online) != online) atomic_store(&n->state_changed, true);
}

/* ---- the metric table from the tag table ------------------------------------------- */

static bool is_node_group(const char *g)
{
    return !strcmp(g, "sys") || !strcmp(g, "io") || !strcmp(g, "plc");
}

static uint32_t spb_type(const mdcu_tag_desc_t *d, bool scaled)
{
    switch ((mdcu_tag_type_t)d->type) {
    case MDCU_TT_BOOL: return SPB_BOOLEAN;
    case MDCU_TT_U16:  return scaled ? SPB_DOUBLE : SPB_UINT16;
    case MDCU_TT_I16:  return scaled ? SPB_DOUBLE : SPB_INT16;
    case MDCU_TT_U32:  return scaled ? SPB_DOUBLE : SPB_UINT32;
    case MDCU_TT_I32:  return scaled ? SPB_DOUBLE : SPB_INT32;
    case MDCU_TT_U64:  return scaled ? SPB_DOUBLE : SPB_UINT64;
    case MDCU_TT_I64:  return scaled ? SPB_DOUBLE : SPB_INT64;
    case MDCU_TT_F32:  return scaled ? SPB_DOUBLE : SPB_FLOAT;
    case MDCU_TT_F64:  return SPB_DOUBLE;
    case MDCU_TT_STR:  return SPB_STRING;
    }
    return 0;
}

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ULL;
    return h;
}

static int dev_index(dev_t_ *dev, uint32_t *ndev, const char *name, bool add)
{
    for (uint32_t i = 0; i < *ndev; i++)
        if (!strcmp(dev[i].name, name)) return (int)i;
    if (!add || *ndev >= SPN_MAX_DEV) return -2;
    snprintf(dev[*ndev].name, sizeof(dev[0].name), "%s", name);
    return (int)(*ndev)++;
}

static void free_table(metric_t *m, uint32_t nm)
{
    for (uint32_t i = 0; i < nm; i++) free(m[i].str);
    free(m);
}

/* Reads one value into an encoder metric; false if the tag cannot be read. */
static bool read_value(const metric_t *x, mdcu_tag_val_t *v, spb_metric_t *o, int64_t wall, bool *null, int32_t *q,
                       uint64_t *raw)
{
    memset(o, 0, sizeof(*o));
    o->datatype = x->dt;
    if (mdcu_tag_read(&x->ref, x->elem, v) != 0) {
        *null = true;
        *q = QUALITY_BAD;
        *raw = 0;
        o->is_null = true;
        o->ts = (uint64_t)wall;
        return false;
    }
    *null = v->quality == MDCU_Q_WAITING || v->age_ms == MDCU_TAG_NEVER;
    *q = v->quality == MDCU_Q_GOOD ? QUALITY_GOOD : QUALITY_BAD;
    memcpy(raw, &v->raw, sizeof(*raw));
    o->is_null = *null;
    o->ts = (uint64_t)(*null ? wall : wall - (int64_t)v->age_ms);
    switch (x->dt) {
    case SPB_BOOLEAN: o->v.b = v->raw.u != 0; break;
    case SPB_UINT16: case SPB_UINT32: case SPB_UINT64: o->v.u = v->raw.u; break;
    case SPB_INT16: case SPB_INT32: case SPB_INT64: o->v.i = v->raw.i; break;
    case SPB_FLOAT: o->v.f = (float)v->raw.f; break;
    case SPB_DOUBLE: o->v.d = v->value; break;
    case SPB_STRING: o->v.s = v->str; break;
    }
    return true;
}

static void remember(metric_t *x, bool null, int32_t q, uint64_t raw, const mdcu_tag_val_t *v)
{
    x->have = true;
    x->null = null;
    x->q = q;
    x->raw = raw;
    x->value = v->value;
    if (x->tt == MDCU_TT_STR) {
        free(x->str);
        x->str = strdup(v->str);
    }
}

/* Rebuild from the tag table: the tags of the enabled publish rules.
 * Returns true if the host must be told (new births). */
static bool rebuild(spn_t *n, int64_t wall)
{
    uint32_t count = mdcu_tag_count(), cap = 0, nm = 0, ndev = 0;
    metric_t *m = NULL;
    dev_t_ dev[SPN_MAX_DEV];
    uint64_t sig = 1469598103934665603ULL;
    for (uint32_t i = 0; i < count; i++) {
        mdcu_tag_ref_t ref;
        mdcu_tag_desc_t d;
        if (mdcu_tag_at(i, &ref) != 0 || mdcu_tag_desc(&ref, &d) != 0) continue;
        char group[MDCU_TAG_ID_LEN];
        const char *dot = strchr(d.id, '.');
        size_t gl = dot ? (size_t)(dot - d.id) : strlen(d.id);
        memcpy(group, d.id, gl);
        group[gl] = 0;
        uint16_t in_rules = 0;                        /* only tags of the publish rules are metrics */
        for (uint32_t r = 0; r < n->c->n_rules; r++) {
            const mqc_rule_t *rule = &n->c->rules[r];
            if (!rule->enabled) continue;
            for (uint32_t k = 0; k < rule->n_tags; k++)
                if (mqc_tag_item_matches(rule->tags[k], d.id)) { in_rules |= (uint16_t)(1u << r); break; }
        }
        if (!in_rules) continue;
        int di = -1;
        if (dot && !is_node_group(group)) {
            di = dev_index(dev, &ndev, group, true);
            if (di < 0) { fprintf(stderr, "[SPB] more than %d devices: %s left out\n", SPN_MAX_DEV, d.id); continue; }
        }
        bool scaled = d.scale != 1.0 || d.offset != 0.0;
        uint32_t dt = spb_type(&d, scaled);
        if (!dt) continue;
        for (uint16_t e = 0; e < (d.count ? d.count : 1); e++) {
            if (nm == cap) {
                cap = cap ? cap * 2 : 64;
                metric_t *g = realloc(m, cap * sizeof(*m));
                if (!g) { fprintf(stderr, "[SPB] out of memory\n"); free_table(m, nm); return false; }
                m = g;
            }
            metric_t *x = &m[nm];
            memset(x, 0, sizeof(*x));
            const char *rest = di >= 0 ? dot + 1 : d.id;
            int k = snprintf(x->name, sizeof(x->name), "%s", rest);
            for (char *p = x->name; *p; p++)
                if (*p == '.') *p = '/';
            if (d.count > 1) snprintf(x->name + k, sizeof(x->name) - (size_t)k, "/%u", e);
            x->dev = di;
            x->ref = ref;
            x->elem = e;
            x->tt = d.type;
            x->scaled = scaled;
            x->dt = dt;
            x->alias = REBIRTH_ALIAS + 1 + nm;
            snprintf(x->unit, sizeof(x->unit), "%s", d.unit);
            if (d.label[0] && strcmp(d.label, d.id)) snprintf(x->doc, sizeof(x->doc), "%s", d.label);
            x->rules = in_rules;
            const char *dn = di >= 0 ? dev[di].name : "";
            sig = fnv(sig, dn, strlen(dn) + 1);
            sig = fnv(sig, x->name, strlen(x->name) + 1);
            sig = fnv(sig, &x->dt, sizeof(x->dt));
            sig = fnv(sig, x->unit, strlen(x->unit) + 1);
            sig = fnv(sig, x->doc, strlen(x->doc) + 1);
            nm++;
        }
    }
    for (uint32_t r = 0; r < n->c->n_rules; r++) {  /* trigger / control tags: the table may have moved */
        mqc_method_t m = n->c->rules[r].method;
        if (m == MQC_BIT || m == MQC_LEAVE_RANGE || m == MQC_ENTER_RANGE) mqs_resolve(&n->c->rules[r], &n->rt[r].src);
    }
    bool changed = !n->built || sig != n->sig;
    if (!changed) {                                   /* same metrics: keep what the host has */
        for (uint32_t i = 0; i < nm && i < n->nm; i++) {
            m[i].have = n->m[i].have;
            m[i].null = n->m[i].null;
            m[i].q = n->m[i].q;
            m[i].raw = n->m[i].raw;
            m[i].value = n->m[i].value;
            m[i].str = n->m[i].str;
            n->m[i].str = NULL;
        }
    } else {                                          /* the values now are the starting point */
        for (uint32_t i = 0; i < nm; i++) {
            mdcu_tag_val_t v;
            spb_metric_t o;
            bool null;
            int32_t q;
            uint64_t raw;
            read_value(&m[i], &v, &o, wall, &null, &q, &raw);
            remember(&m[i], null, q, raw, &v);
        }
        if (n->built && n->born) {                    /* removed devices: DDEATH (§7.1) */
            for (uint32_t i = 0; i < n->ndev; i++) {
                if (dev_index(dev, &ndev, n->dev[i].name, false) >= 0) continue;
                char t[260];
                snprintf(t, sizeof(t), "spBv1.0/%s/DDEATH/%s/%s", n->group, n->node, n->dev[i].name);
                spb_buf_reset(&n->buf);
                spb_payload_timestamp(&n->buf, (uint64_t)wall);
                spb_payload_seq(&n->buf, n->seq);
                n->seq = (n->seq + 1) & 255;
                if (mql_publish(n->l, t, n->buf.b, n->buf.n, 0, false) == 0)
                    fprintf(stderr, "[SPB] DDEATH %s (no longer in the tag list)\n", n->dev[i].name);
            }
        }
    }
    free_table(n->m, n->nm);
    n->m = m;
    n->nm = nm;
    memcpy(n->dev, dev, sizeof(dev));
    n->ndev = ndev;
    n->sig = sig;
    bool was = n->built;
    n->built = true;
    return changed && was;
}

/* ---- births ------------------------------------------------------------------------ */

static void birth_metric(spn_t *n, metric_t *x, int64_t wall)
{
    mdcu_tag_val_t v;
    spb_metric_t o;
    bool null;
    int32_t q;
    uint64_t raw;
    read_value(x, &v, &o, wall, &null, &q, &raw);
    o.name = x->name;
    o.alias = x->alias;
    o.has_alias = true;
    o.unit = x->unit;
    o.doc = x->doc;
    o.has_quality = true;
    o.quality = q;
    spb_payload_metric(&n->buf, &o);
    remember(x, null, q, raw, &v);
}

static int send_birth(spn_t *n, const char *topic, const char *what)
{
    if (n->buf.oom) { fprintf(stderr, "[SPB] out of memory for %s\n", what); return -1; }
    if (n->buf.n > SPN_MAX_BIRTH)
        fprintf(stderr, "[SPB] %s is %zu bytes (over %d): the broker may refuse it\n", what, n->buf.n, SPN_MAX_BIRTH);
    return mql_publish(n->l, topic, n->buf.b, n->buf.n, 0, false);
}

static bool births(spn_t *n, int64_t wall)
{
    unsigned bd = atomic_load(&n->bdseq);
    n->seq = 0;
    n->session++;                                     /* everything buffered before is history now */
    spb_buf_reset(&n->buf);
    spb_payload_timestamp(&n->buf, (uint64_t)wall);
    spb_payload_seq(&n->buf, n->seq);
    spb_metric_t bm = { .name = SPB_BDSEQ, .datatype = SPB_UINT64, .v.u = bd };
    spb_metric_t rb = { .name = SPB_REBIRTH, .alias = REBIRTH_ALIAS, .has_alias = true, .datatype = SPB_BOOLEAN,
                        .ts = (uint64_t)wall, .v.b = false };
    spb_payload_metric(&n->buf, &bm);
    spb_payload_metric(&n->buf, &rb);
    uint32_t node_metrics = 0;
    for (uint32_t i = 0; i < n->nm; i++)
        if (n->m[i].dev < 0) { birth_metric(n, &n->m[i], wall); node_metrics++; }
    size_t nbytes = n->buf.n;
    if (send_birth(n, n->t_nbirth, "NBIRTH") != 0) return false;
    n->seq = 1;
    for (uint32_t d = 0; d < n->ndev; d++) {
        char t[260];
        snprintf(t, sizeof(t), "spBv1.0/%s/DBIRTH/%s/%s", n->group, n->node, n->dev[d].name);
        spb_buf_reset(&n->buf);
        spb_payload_timestamp(&n->buf, (uint64_t)wall);
        spb_payload_seq(&n->buf, n->seq);
        for (uint32_t i = 0; i < n->nm; i++)
            if (n->m[i].dev == (int)d) birth_metric(n, &n->m[i], wall);
        if (send_birth(n, t, "DBIRTH") != 0) return false;
        n->seq = (n->seq + 1) & 255;
    }
    n->births++;
    n->last_birth_ms = wall;
    fprintf(stderr, "[SPB] NBIRTH bdSeq %u: %u node metrics (%zu bytes), %u devices, %u metrics in all\n", bd,
            node_metrics, nbytes, n->ndev, n->nm);
    return true;
}

/* ---- DATA by publish rules (§7.3) -------------------------------------------------- */

/* One DATA message for the node (dev -1) or a device: every metric of the rules that
 * fired this tick, as it is now, changed or not. */
static void data_for(spn_t *n, int dev, int64_t wall)
{
    uint32_t changed = 0;
    spb_buf_reset(&n->buf);
    uint32_t sess = n->session;
    uint8_t hdr[HDR] = { (uint8_t)sess, (uint8_t)(sess >> 8), (uint8_t)(sess >> 16), (uint8_t)(sess >> 24) };
    for (uint32_t i = 0; i < n->nm; i++) {
        metric_t *x = &n->m[i];
        if (x->dev != dev || !x->due) continue;
        mdcu_tag_val_t v;
        spb_metric_t o;
        bool null;
        int32_t q;
        uint64_t raw;
        read_value(x, &v, &o, wall, &null, &q, &raw);
        if (!changed) spb_payload_timestamp(&n->buf, (uint64_t)wall);
        o.has_alias = true;
        o.alias = x->alias;
        /* the datatype stays in: spec 3.0 says SHOULD NOT, but Ignition's MQTT Engine needs it to
         * read the value and drops DATA without it (only births updated its tags) */
        if (q != x->q || q != QUALITY_GOOD) { o.has_quality = true; o.quality = q; }
        spb_payload_metric(&n->buf, &o);
        remember(x, null, q, raw, &v);
        n->sent_rules |= x->rules & n->due_rules;
        changed++;
    }
    if (!changed) return;
    if (n->buf.oom) { fprintf(stderr, "[SPB] out of memory for DATA\n"); return; }
    char t[260];
    if (dev < 0) snprintf(t, sizeof(t), "%s", n->t_ndata);
    else snprintf(t, sizeof(t), "spBv1.0/%s/DDATA/%s/%s", n->group, n->node, n->dev[dev].name);
    /* [session][payload without seq]: seq is added when it is sent */
    size_t len = HDR + n->buf.n;
    uint8_t *p = malloc(len);
    if (!p) return;
    memcpy(p, hdr, HDR);
    memcpy(p + HDR, n->buf.b, n->buf.n);
    int rc = mql_push(n->l, t, p, len);
    free(p);
    if (rc < 0) fprintf(stderr, "[SPB] DATA for %s with %u metrics not buffered (%zu bytes)\n",
                        dev < 0 ? "the node" : n->dev[dev].name, changed, len);
    else n->data_sent++;
}

static char *on_send(void *ud, const char *payload, size_t len, size_t *out_len)
{
    spn_t *n = ud;
    if (len < HDR) return NULL;
    const uint8_t *b = (const uint8_t *)payload;
    uint32_t sess = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    if (spb_for_send(b + HDR, len - HDR, n->seq, sess != n->session, &n->tmp) != 0 || n->tmp.oom) {
        fprintf(stderr, "[SPB] buffered DATA not readable; sent without seq\n");
        char *c = malloc(len - HDR);
        if (c) memcpy(c, b + HDR, len - HDR);
        *out_len = len - HDR;
        return c;
    }
    n->seq = (n->seq + 1) & 255;
    char *c = malloc(n->tmp.n);
    if (!c) return NULL;
    memcpy(c, n->tmp.b, n->tmp.n);
    *out_len = n->tmp.n;
    return c;
}

/* ---- public ------------------------------------------------------------------------ */

spn_t *spn_start(const mqc_config_t *c, const char *bdseq_file)
{
    spn_t *n = calloc(1, sizeof(*n));
    if (!n) return NULL;
    n->c = c;
    spb_buf_init(&n->buf);
    spb_buf_init(&n->tmp);
    snprintf(n->group, sizeof(n->group), "%s", c->spb.group_id);
    mqc_spb_edge_node_id(c, n->node, sizeof(n->node));
    mqc_client_id(c, n->client_id, sizeof(n->client_id));
    snprintf(n->t_nbirth, sizeof(n->t_nbirth), "spBv1.0/%s/NBIRTH/%s", n->group, n->node);
    snprintf(n->t_ndata, sizeof(n->t_ndata), "spBv1.0/%s/NDATA/%s", n->group, n->node);
    snprintf(n->t_ndeath, sizeof(n->t_ndeath), "spBv1.0/%s/NDEATH/%s", n->group, n->node);
    snprintf(n->t_ncmd, sizeof(n->t_ncmd), "spBv1.0/%s/NCMD/%s", n->group, n->node);
    n->host_wanted = c->spb.primary_host_id[0] != 0;
    snprintf(n->t_state, sizeof(n->t_state), "spBv1.0/STATE/%s", c->spb.primary_host_id);
    snprintf(n->t_state22, sizeof(n->t_state22), "STATE/%s", c->spb.primary_host_id);
    atomic_store(&n->host_online, !n->host_wanted);
    snprintf(n->bdseq_file, sizeof(n->bdseq_file), "%s", bdseq_file);
    n->bdseq_last = -1;
    FILE *f = fopen(bdseq_file, "r");
    if (f) {
        unsigned v;
        if (fscanf(f, "%u", &v) == 1 && v < 256) n->bdseq_last = (int)v;
        fclose(f);
    }
    n->gen = mdcu_tag_generation();
    rebuild(n, now_ms(CLOCK_REALTIME));

    mql_opts_t o = { .name = "SPB", .client_id = n->client_id, .qos = 0, .on_message = on_message,
                     .on_send = on_send, .before_connect = before_connect, .ud = n, .stagger_ms = 500 };
    o.subs[o.n_subs++] = n->t_ncmd;
    if (n->host_wanted) {
        o.subs[o.n_subs++] = n->t_state;
        o.subs[o.n_subs++] = n->t_state22;
    }
    n->l = mql_start(c, &o);
    if (!n->l) { spb_buf_free(&n->buf); spb_buf_free(&n->tmp); free_table(n->m, n->nm); free(n); return NULL; }
    fprintf(stderr, "[SPB] edge node %s/%s as %s: %u node metrics and %u devices, %u metrics%s%s\n", n->group, n->node,
            n->client_id, n->nm, n->ndev, n->nm, n->host_wanted ? ", primary host " : "",
            n->host_wanted ? c->spb.primary_host_id : "");
    return n;
}

void spn_tick(spn_t *n, int64_t wall, int64_t mono)
{
    uint32_t gen = mdcu_tag_generation();
    if (gen != n->gen) {
        n->gen = gen;
        if (rebuild(n, wall)) {
            uint32_t k = mql_clear(n->l);
            fprintf(stderr, "[SPB] tag list changed: new births%s", k ? "" : "\n");
            if (k) fprintf(stderr, ", %u buffered DATA dropped (their aliases are gone)\n", k);
            if (n->born) n->need_birth = true;
        }
    }
    if (mql_take_connect(n->l)) {
        n->born = false;
        n->need_birth = true;
    }
    bool host = atomic_load(&n->host_online);
    if (atomic_exchange(&n->state_changed, false)) {
        fprintf(stderr, "[SPB] primary host %s is %s\n", n->c->spb.primary_host_id, host ? "online" : "offline");
        if (!host && n->born) {                       /* spec 3.0: NDEATH and disconnect */
            spb_buf_reset(&n->buf);
            ndeath_payload(&n->buf, atomic_load(&n->bdseq));
            (void)mql_publish(n->l, n->t_ndeath, n->buf.b, n->buf.n, 1, false);
            mql_reconnect(n->l);
            n->born = false;
            n->need_birth = true;
        }
    }
    if (n->need_birth && host) {
        mql_status_t s;
        mql_status(n->l, &s);
        if (s.connected && births(n, wall)) {
            n->need_birth = false;
            n->born = true;
            n->last_rebirth_mono = mono;
            mql_release(n->l);
        }
    }
    if (n->born && atomic_load(&n->rebirth_req) && mono - n->last_rebirth_mono >= SPN_REBIRTH_MIN_MS) {
        atomic_store(&n->rebirth_req, false);
        fprintf(stderr, "[SPB] rebirth requested\n");
        if (births(n, wall)) n->rebirths++;
        n->last_rebirth_mono = mono;
    }
    if (n->built) {
        uint16_t force = 0;
        for (uint32_t r = 0; r < n->c->n_rules; r++) {
            const mqc_rule_t *c = &n->c->rules[r];
            rule_rt_t *rt = &n->rt[r];
            if (!c->enabled) continue;
            bool fire = false;
            if (c->method == MQC_PERIODIC) {
                fire = mqr_period_due(&rt->period, c->align ? wall : mono, c->period_s, c->align);
            } else if (c->method == MQC_BIT) {
                bool v = false, good = mqs_read_bit(&c->trigger, &rt->src.ref_tag, &v);
                uint32_t sup;
                if (mqr_bit_sample(&rt->bit, good, v, c->edge)) fire = mqr_limit_offer(&rt->limit, mono);
                if (!fire) fire = mqr_limit_tick(&rt->limit, mono, &sup);
            } else if (c->method == MQC_LEAVE_RANGE || c->method == MQC_ENTER_RANGE) {
                double v = 0;                         /* as JSON: hysteresis, first good value at start */
                bool good = mqs_read_number(&c->control, &rt->src.ref_tag, &v);
                uint32_t sup;
                mqr_range_ev_t ev = mqr_range_sample(&rt->range, c->method, c->low, c->high, c->hysteresis, good, v);
                if (ev.fire) fire = mqr_limit_offer(&rt->limit, mono);
                if (!fire) fire = mqr_limit_tick(&rt->limit, mono, &sup);
            }
            if (fire) force |= (uint16_t)(1u << r);
        }
        n->due_rules = force;
        n->sent_rules = 0;
        for (uint32_t i = 0; i < n->nm; i++) n->m[i].due = (n->m[i].rules & force) != 0;
        if (force) {
            data_for(n, -1, wall);
            for (uint32_t d = 0; d < n->ndev; d++) data_for(n, (int)d, wall);
        }
        for (uint32_t r = 0; r < n->c->n_rules; r++) {
            if (!(n->sent_rules >> r & 1)) continue;
            n->rt[r].fired++;
            n->rt[r].last_wall = wall;
        }
    }
    mql_pump(n->l);
}

void spn_stop(spn_t *n)
{
    if (!n) return;
    spb_buf_reset(&n->buf);
    ndeath_payload(&n->buf, atomic_load(&n->bdseq));
    mql_stop(n->l, n->t_ndeath, n->buf.b, n->buf.n, false);
    free_table(n->m, n->nm);
    spb_buf_free(&n->buf);
    spb_buf_free(&n->tmp);
    free(n);
}

void spn_status(spn_t *n, spn_status_t *out)
{
    memset(out, 0, sizeof(*out));
    mql_status(n->l, &out->link);
    bool host = atomic_load(&n->host_online);
    if (!out->link.connected) out->state = out->link.err == MQL_E_NONE ? "connecting" : "error";
    else if (n->born) out->state = "online";
    else out->state = host ? "connecting" : "waiting for host";
    out->bdseq = atomic_load(&n->bdseq);
    out->metrics = n->nm;
    out->devices = n->ndev;
    out->births = n->births;
    out->rebirths = n->rebirths;
    out->data_sent = n->data_sent;
    out->host_online = host;
    out->last_birth_ms = n->last_birth_ms;
    snprintf(out->node, sizeof(out->node), "%s", n->node);
    snprintf(out->group, sizeof(out->group), "%s", n->group);
    snprintf(out->client_id, sizeof(out->client_id), "%s", n->client_id);
    out->n_rules = n->c->n_rules;
    for (uint32_t r = 0; r < n->c->n_rules; r++) {
        out->rules[r].fired = n->rt[r].fired;
        out->rules[r].last_ms = n->rt[r].last_wall;
        for (uint32_t i = 0; i < n->nm; i++) out->rules[r].metrics += n->m[i].rules >> r & 1;
    }
}
