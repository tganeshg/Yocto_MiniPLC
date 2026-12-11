/* Sparkplug B payloads, see spb_encode.h. */
#include "spb_encode.h"

#include <stdlib.h>
#include <string.h>

enum { WIRE_VARINT = 0, WIRE_64 = 1, WIRE_LEN = 2, WIRE_32 = 5 };

void spb_buf_init(spb_buf_t *w) { memset(w, 0, sizeof(*w)); }
void spb_buf_free(spb_buf_t *w) { free(w->b); memset(w, 0, sizeof(*w)); }
void spb_buf_reset(spb_buf_t *w) { w->n = 0; w->oom = false; }

static void put(spb_buf_t *w, const void *p, size_t n)
{
    if (w->oom) return;
    if (w->n + n > w->cap) {
        size_t cap = w->cap ? w->cap : 256;
        while (cap < w->n + n) cap *= 2;
        uint8_t *b = realloc(w->b, cap);
        if (!b) { w->oom = true; return; }
        w->b = b;
        w->cap = cap;
    }
    memcpy(w->b + w->n, p, n);
    w->n += n;
}

void spb_put_varint(spb_buf_t *w, uint64_t v)
{
    uint8_t b[10];
    size_t n = 0;
    do {
        b[n] = (uint8_t)(v & 0x7F);
        v >>= 7;
        if (v) b[n] |= 0x80;
        n++;
    } while (v);
    put(w, b, n);
}

void spb_put_key(spb_buf_t *w, uint32_t field, uint32_t wire) { spb_put_varint(w, ((uint64_t)field << 3) | wire); }

void spb_put_uint(spb_buf_t *w, uint32_t field, uint64_t v)
{
    spb_put_key(w, field, WIRE_VARINT);
    spb_put_varint(w, v);
}

void spb_put_bytes(spb_buf_t *w, uint32_t field, const void *p, size_t n)
{
    spb_put_key(w, field, WIRE_LEN);
    spb_put_varint(w, n);
    put(w, p, n);
}

void spb_put_string(spb_buf_t *w, uint32_t field, const char *s) { spb_put_bytes(w, field, s, strlen(s)); }

static void put_fixed32(spb_buf_t *w, uint32_t field, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    spb_put_key(w, field, WIRE_32);
    put(w, b, 4);
}

static void put_fixed64(spb_buf_t *w, uint32_t field, uint64_t v)
{
    uint8_t b[8];
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (8 * i));
    spb_put_key(w, field, WIRE_64);
    put(w, b, 8);
}

static void put_float(spb_buf_t *w, uint32_t field, float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    put_fixed32(w, field, u);
}

static void put_double(spb_buf_t *w, uint32_t field, double d)
{
    uint64_t u;
    memcpy(&u, &d, 8);
    put_fixed64(w, field, u);
}

/* A nested message as a length-delimited field. */
static void put_sub(spb_buf_t *w, uint32_t field, const spb_buf_t *sub)
{
    if (sub->oom) { w->oom = true; return; }
    spb_put_bytes(w, field, sub->b, sub->n);
}

void spb_payload_timestamp(spb_buf_t *w, uint64_t ms) { spb_put_uint(w, 1, ms); }
void spb_payload_seq(spb_buf_t *w, uint64_t seq) { spb_put_uint(w, 3, seq); }

static void property_string(spb_buf_t *keys_vals, const char *key, const char *s, spb_buf_t *tmp)
{
    spb_put_string(keys_vals, 1, key);
    spb_buf_reset(tmp);
    spb_put_uint(tmp, 1, SPB_STRING);
    spb_put_string(tmp, 8, s);
    put_sub(keys_vals, 2, tmp);
}

static void property_int32(spb_buf_t *keys_vals, const char *key, int32_t v, spb_buf_t *tmp)
{
    spb_put_string(keys_vals, 1, key);
    spb_buf_reset(tmp);
    spb_put_uint(tmp, 1, SPB_INT32);
    spb_put_uint(tmp, 3, (uint32_t)v);
    put_sub(keys_vals, 2, tmp);
}

void spb_payload_metric(spb_buf_t *w, const spb_metric_t *m)
{
    spb_buf_t mt, ps, tmp;
    spb_buf_init(&mt);
    spb_buf_init(&ps);
    spb_buf_init(&tmp);

    if (m->name) spb_put_string(&mt, 1, m->name);
    if (m->has_alias) spb_put_uint(&mt, 2, m->alias);
    if (m->ts) spb_put_uint(&mt, 3, m->ts);
    if (!m->no_datatype) spb_put_uint(&mt, 4, m->datatype);
    if (m->is_historical) spb_put_uint(&mt, 5, 1);
    if (m->is_null) spb_put_uint(&mt, 7, 1);

    /* PropertySet: all keys, then all values would also be valid; key/value pairs
     * interleaved keep the two lists in step and are just as valid protobuf. */
    if (m->unit && m->unit[0]) property_string(&ps, "engUnit", m->unit, &tmp);
    if (m->has_quality) property_int32(&ps, "Quality", m->quality, &tmp);
    if (m->doc && m->doc[0]) property_string(&ps, "Documentation", m->doc, &tmp);
    if (ps.n || ps.oom) put_sub(&mt, 9, &ps);

    if (!m->is_null) {
        switch (m->datatype) {
        case SPB_INT8: case SPB_INT16: case SPB_INT32:
            spb_put_uint(&mt, 10, (uint32_t)(int32_t)m->v.i);
            break;
        case SPB_UINT8: case SPB_UINT16: case SPB_UINT32:
            spb_put_uint(&mt, 10, (uint32_t)m->v.u);
            break;
        case SPB_INT64:
            spb_put_uint(&mt, 11, (uint64_t)m->v.i);
            break;
        case SPB_UINT64: case SPB_DATETIME:
            spb_put_uint(&mt, 11, m->v.u);
            break;
        case SPB_FLOAT:   put_float(&mt, 12, m->v.f); break;
        case SPB_DOUBLE:  put_double(&mt, 13, m->v.d); break;
        case SPB_BOOLEAN: spb_put_uint(&mt, 14, m->v.b ? 1 : 0); break;
        case SPB_STRING:  spb_put_string(&mt, 15, m->v.s ? m->v.s : ""); break;
        default: break;
        }
    }
    put_sub(w, 2, &mt);
    spb_buf_free(&mt);
    spb_buf_free(&ps);
    spb_buf_free(&tmp);
}

/* ---- reading ----------------------------------------------------------------- */

typedef struct { const uint8_t *p, *end; } rd_t;

static int get_varint(rd_t *r, uint64_t *v)
{
    *v = 0;
    for (int s = 0; s < 64; s += 7) {
        if (r->p >= r->end) return -1;
        uint8_t b = *r->p++;
        *v |= (uint64_t)(b & 0x7F) << s;
        if (!(b & 0x80)) return 0;
    }
    return -1;
}

/* Next field: its number and wire type; for WIRE_LEN *sub is the content, for
 * WIRE_VARINT *v the value. Other wire types are skipped over. */
static int next_field(rd_t *r, uint32_t *field, uint32_t *wire, uint64_t *v, rd_t *sub)
{
    uint64_t key;
    if (get_varint(r, &key) != 0) return -1;
    *field = (uint32_t)(key >> 3);
    *wire = (uint32_t)(key & 7);
    if (*field == 0) return -1;
    switch (*wire) {
    case WIRE_VARINT: return get_varint(r, v);
    case WIRE_64:     if (r->end - r->p < 8) return -1; r->p += 8; return 0;
    case WIRE_32:     if (r->end - r->p < 4) return -1; r->p += 4; return 0;
    case WIRE_LEN: {
        uint64_t n;
        if (get_varint(r, &n) != 0 || n > (uint64_t)(r->end - r->p)) return -1;
        sub->p = r->p;
        sub->end = r->p + n;
        r->p += n;
        return 0;
    }
    default: return -1;                       /* groups (3, 4) are not used by Sparkplug */
    }
}

int spb_parse_ncmd(const uint8_t *p, size_t n, bool has_alias, uint64_t rebirth_alias,
                   bool *rebirth, char *other, size_t other_len)
{
    rd_t r = { p, p + n };
    *rebirth = false;
    if (other_len) other[0] = 0;
    while (r.p < r.end) {
        uint32_t f, wt;
        uint64_t v = 0;
        rd_t sub = { 0, 0 };
        if (next_field(&r, &f, &wt, &v, &sub) != 0) return -1;
        if (f != 2 || wt != WIRE_LEN) continue;   /* only metrics matter */
        char name[96] = "";
        bool named = false, aliased = false, has_bool = false, bval = false;
        uint64_t alias = 0;
        while (sub.p < sub.end) {
            uint32_t mf, mw;
            uint64_t mv = 0;
            rd_t s2 = { 0, 0 };
            if (next_field(&sub, &mf, &mw, &mv, &s2) != 0) return -1;
            if (mf == 1 && mw == WIRE_LEN) {
                size_t k = (size_t)(s2.end - s2.p);
                if (k >= sizeof(name)) k = sizeof(name) - 1;
                memcpy(name, s2.p, k);
                name[k] = 0;
                named = true;
            } else if (mf == 2 && mw == WIRE_VARINT) {
                alias = mv;
                aliased = true;
            } else if (mf == 14 && mw == WIRE_VARINT) {
                has_bool = true;
                bval = mv != 0;
            }
        }
        bool is_rebirth = (named && !strcmp(name, SPB_REBIRTH)) || (!named && aliased && has_alias && alias == rebirth_alias);
        if (is_rebirth) {
            if (has_bool && bval) *rebirth = true;
        } else if (other_len && !other[0]) {
            if (named) {
                size_t k = strlen(name);
                if (k >= other_len) k = other_len - 1;
                memcpy(other, name, k);
                other[k] = 0;
            } else {
                (void)aliased;
                strncpy(other, "(alias)", other_len - 1);
                other[other_len - 1] = 0;
            }
        }
    }
    return 0;
}

int spb_for_send(const uint8_t *in, size_t n, uint64_t seq, bool historical, spb_buf_t *out)
{
    rd_t r = { in, in + n };
    spb_buf_reset(out);
    spb_payload_seq(out, seq);
    if (!historical) {
        rd_t chk = r;                              /* still check it is a payload */
        while (chk.p < chk.end) {
            uint32_t f, wt;
            uint64_t v;
            rd_t sub;
            if (next_field(&chk, &f, &wt, &v, &sub) != 0) return -1;
        }
        put(out, in, n);
        return out->oom ? -1 : 0;
    }
    spb_buf_t mt;
    spb_buf_init(&mt);
    while (r.p < r.end) {
        const uint8_t *start = r.p;
        uint32_t f, wt;
        uint64_t v = 0;
        rd_t sub = { 0, 0 };
        if (next_field(&r, &f, &wt, &v, &sub) != 0) { spb_buf_free(&mt); return -1; }
        if (f == 2 && wt == WIRE_LEN) {
            spb_buf_reset(&mt);
            put(&mt, sub.p, (size_t)(sub.end - sub.p));
            spb_put_uint(&mt, 5, 1);               /* is_historical: the last one counts */
            put_sub(out, 2, &mt);
        } else if (f != 3) {                       /* a seq already there is replaced */
            put(out, start, (size_t)(r.p - start));
        }
    }
    spb_buf_free(&mt);
    return out->oom ? -1 : 0;
}
