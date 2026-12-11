/* What the publisher reads from the pool, see mqtt_source.h. */
#include "mqtt_source.h"

#include "mqtt_rules.h"

#include <mdcu_pool.h>

#include <json-c/json.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

uint32_t mqs_generation(void) { return mdcu_tag_generation(); }

static void find(const char *id, mqs_tag_t *t)
{
    t->found = mdcu_tag_find(id, &t->ref) == 0;
}

void mqs_resolve(const mqc_rule_t *r, mqs_rule_t *out)
{
    memset(out, 0, sizeof(*out));
    const mqc_ref_t *ref = r->method == MQC_BIT ? &r->trigger : &r->control;
    if (r->method != MQC_PERIODIC && ref->reg < 0) find(ref->tag, &out->ref_tag);

    uint32_t n = mdcu_tag_count();
    for (uint32_t k = 0; k < r->n_tags; k++) {
        for (uint32_t i = 0; i < n; i++) {
            mdcu_tag_ref_t tr;
            mdcu_tag_desc_t d;
            if (mdcu_tag_at(i, &tr) != 0 || mdcu_tag_desc(&tr, &d) != 0) continue;
            if (!mqc_tag_item_matches(r->tags[k], d.id)) continue;
            bool dup = false;
            for (uint32_t j = 0; j < out->n_data && !dup; j++) dup = !strcmp(out->ids[j], d.id);
            if (dup) continue;
            out->n_wanted++;
            if (out->n_data == MQS_MAX_DATA) continue;
            snprintf(out->ids[out->n_data], MDCU_TAG_ID_LEN, "%s", d.id);
            out->data[out->n_data].ref = tr;
            out->data[out->n_data].found = true;
            out->n_data++;
        }
    }
}

static bool numeric(mdcu_tag_type_t t) { return t != MDCU_TT_STR; }

bool mqs_read_bit(const mqc_ref_t *ref, const mqs_tag_t *t, bool *value)
{
    if (ref->reg >= 0) {
        uint16_t w;
        if (mdcu_read_block((uint32_t)ref->reg, &w, 1) != 0) return false;
        *value = mqr_bit_of(w, ref->bit);
        return true;
    }
    mdcu_tag_val_t v;
    if (!t->found || mdcu_tag_read(&t->ref, 0, &v) != 0 || v.quality != MDCU_Q_GOOD) return false;
    switch (v.type) {
    case MDCU_TT_BOOL: case MDCU_TT_U16: case MDCU_TT_U32: case MDCU_TT_U64:
        *value = mqr_bit_of((uint32_t)v.raw.u, ref->bit);
        return true;
    case MDCU_TT_I16: case MDCU_TT_I32: case MDCU_TT_I64:
        *value = mqr_bit_of((uint32_t)v.raw.i, ref->bit);
        return true;
    default:
        return false;                       /* a float or text has no bits */
    }
}

bool mqs_read_number(const mqc_ref_t *ref, const mqs_tag_t *t, double *value)
{
    if (ref->reg >= 0) {
        uint16_t w[2] = { 0, 0 };
        if (mdcu_read_block((uint32_t)ref->reg, w, (uint32_t)mqc_regtype_words(ref->type)) != 0) return false;
        *value = mqr_reg_value(w, ref->type);
        return isfinite(*value);
    }
    mdcu_tag_val_t v;
    if (!t->found || mdcu_tag_read(&t->ref, 0, &v) != 0 || v.quality != MDCU_Q_GOOD || !numeric(v.type)) return false;
    *value = v.type == MDCU_TT_BOOL ? (double)(v.raw.u != 0) : v.value;
    return isfinite(*value);
}

/* ---- JSON, as GET /api/tags/values ------------------------------------------ */

static struct json_object *num(double v, int digits)
{
    char b[32];
    if (!isfinite(v)) return NULL;
    snprintf(b, sizeof(b), "%.*g", digits, v);
    return json_object_new_double_s(v, b);
}

static void clean_text(char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || (unsigned char)*s > 0x7E) *s = '?';
}

/* The same "value" as GET /api/tags/values (rest_tags.c value_json). */
static struct json_object *elem_json(mdcu_tag_val_t *v)
{
    if (v->type == MDCU_TT_BOOL) return json_object_new_boolean(v->raw.u != 0);
    if (v->type == MDCU_TT_STR) { clean_text(v->str); return json_object_new_string(v->str); }
    if ((v->type == MDCU_TT_F32 || v->type == MDCU_TT_F64) && !isfinite(v->raw.f)) return NULL;
    return num(v->value, v->type == MDCU_TT_F32 ? 7 : 12);
}

static struct json_object *value_entry(const mqs_tag_t *t)
{
    struct json_object *e = json_object_new_object();
    mdcu_tag_desc_t d;
    mdcu_tag_val_t v;
    if (!t->found || mdcu_tag_desc(&t->ref, &d) != 0 || mdcu_tag_read(&t->ref, 0, &v) != 0) {
        json_object_object_add(e, "v", NULL);
        json_object_object_add(e, "q", json_object_new_string("bad"));
        json_object_object_add(e, "reason", json_object_new_string("no-tag"));
        return e;
    }
    struct json_object *val = NULL;
    if (v.age_ms != MDCU_TAG_NEVER) {
        if (d.count <= 1) {
            val = elem_json(&v);
        } else {
            val = json_object_new_array();
            for (uint16_t k = 0; k < d.count; k++) {
                mdcu_tag_val_t x;
                if (mdcu_tag_read(&t->ref, k, &x) != 0) break;
                json_object_array_add(val, elem_json(&x));
            }
        }
    }
    json_object_object_add(e, "v", val);
    json_object_object_add(e, "q", json_object_new_string(mdcu_quality_name(v.quality)));
    if (v.quality != MDCU_Q_GOOD && v.age_ms != MDCU_TAG_NEVER)
        json_object_object_add(e, "age", json_object_new_int64(v.age_ms));
    if (v.quality == MDCU_Q_BAD)
        json_object_object_add(e, "reason", json_object_new_string(mdcu_reason_name(v.reason)));
    return e;
}

struct json_object *mqs_values_json(const mqs_rule_t *rr)
{
    struct json_object *o = json_object_new_object();
    for (uint32_t i = 0; i < rr->n_data; i++) json_object_object_add(o, rr->ids[i], value_entry(&rr->data[i]));
    return o;
}

struct json_object *mqs_registers_json(const mqc_rule_t *r)
{
    if (!r->n_ranges) return NULL;
    struct json_object *a = json_object_new_array();
    for (uint32_t k = 0; k < r->n_ranges; k++) {
        uint16_t w[MQC_MAX_REGS];
        struct json_object *g = json_object_new_object(), *words = json_object_new_array();
        uint32_t n = r->ranges[k].count;
        if (mdcu_read_block(r->ranges[k].start, w, n) != 0) {
            json_object_put(words);
            words = NULL;
        } else {
            for (uint32_t i = 0; i < n; i++) json_object_array_add(words, json_object_new_int(w[i]));
        }
        json_object_object_add(g, "start", json_object_new_int(r->ranges[k].start));
        json_object_object_add(g, "words", words);
        json_object_array_add(a, g);
    }
    return a;
}

struct json_object *mqs_tag_meta(const mqs_tag_t *t)
{
    mdcu_tag_desc_t d;
    if (!t->found || mdcu_tag_desc(&t->ref, &d) != 0) return NULL;
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "id", json_object_new_string(d.id));
    json_object_object_add(o, "label", json_object_new_string(d.label));
    json_object_object_add(o, "type", json_object_new_string(mdcu_tag_type_name((mdcu_tag_type_t)d.type)));
    json_object_object_add(o, "unit", json_object_new_string(d.unit));
    json_object_object_add(o, "count", json_object_new_int(d.count));
    json_object_object_add(o, "access", json_object_new_string(d.access == MDCU_ACC_RW ? "rw" : "r"));
    json_object_object_add(o, "source", json_object_new_string(d.source));
    return o;
}
