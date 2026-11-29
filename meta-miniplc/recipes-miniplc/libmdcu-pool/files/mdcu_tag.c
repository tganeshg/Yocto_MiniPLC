/**
 * @file mdcu_tag.c
 * @brief Tag table in the shared pool. See mdcu_tag.h.
 */
#define _GNU_SOURCE
#include "mdcu_pool_int.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static uint64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000U + (uint64_t)t.tv_nsec / 1000000U;
}

/* ===== descriptors ===================================================== */

uint32_t mdcu_tag_elem_words(const mdcu_tag_desc_t *d)
{
    switch (d->type) {
    case MDCU_TT_BOOL: case MDCU_TT_U16: case MDCU_TT_I16: return 1;
    case MDCU_TT_U32:  case MDCU_TT_I32: case MDCU_TT_F32: return 2;
    case MDCU_TT_U64:  case MDCU_TT_I64: case MDCU_TT_F64: return 4;
    case MDCU_TT_STR:  return d->str_words;
    default:           return 0;
    }
}

uint32_t mdcu_tag_words(const mdcu_tag_desc_t *d)
{
    return mdcu_tag_elem_words(d) * d->count;
}

static int text_ok(const char *s, size_t size, bool may_be_empty)
{
    size_t n = strnlen(s, size);
    return n < size && (n > 0 || may_be_empty);
}

/* 'a-z 0-9 _' words separated by single dots. */
static int id_ok(const char *s)
{
    if (!text_ok(s, MDCU_TAG_ID_LEN, false)) return 0;
    for (const char *p = s; *p; p++) {
        if (*p == '.') {
            if (p == s || p[1] == '.' || p[1] == '\0') return 0;
        } else if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) {
            return 0;
        }
    }
    return 1;
}

static int desc_ok(const mdcu_tag_desc_t *d)
{
    uint32_t ew = mdcu_tag_elem_words(d);
    if (!id_ok(d->id) ||
        !text_ok(d->label,  sizeof(d->label),  true) ||
        !text_ok(d->unit,   sizeof(d->unit),   true) ||
        !text_ok(d->source, sizeof(d->source), false))
        return 0;
    if (ew == 0 || d->count == 0 || d->stale_ms == 0 || d->access > MDCU_ACC_RW)
        return 0;
    if (d->type == MDCU_TT_STR && (d->count != 1 || ew > MDCU_TAG_STR_WORDS))
        return 0;
    if ((uint64_t)d->address + (uint64_t)ew * d->count > MDCU_POOL_REGS)
        return 0;
    return isfinite(d->scale) && d->scale != 0.0 && isfinite(d->offset);
}

/* Identity of a tag plus its memory layout (FNV-1a, 64 bit, never 0). */
static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    for (const uint8_t *b = p; n--; b++) h = (h ^ *b) * 0x100000001b3ULL;
    return h;
}
static uint64_t fingerprint(const mdcu_tag_desc_t *d)
{
    uint32_t k[5] = { d->address, d->count, mdcu_tag_elem_words(d), d->type, d->origin };
    uint64_t h = fnv(0xcbf29ce484222325ULL, d->id, strlen(d->id) + 1);
    h = fnv(h, k, sizeof(k));
    return h ? h : 1;
}

uint32_t mdcu_tag_origin(const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    uint64_t h = fnv(0xcbf29ce484222325ULL, b, strnlen(b, sizeof(b)));
    return (uint32_t)(h ^ (h >> 32));
}

/* ===== publisher ======================================================= */

int mdcu_tags_publish(const mdcu_tag_desc_t *tags, uint32_t n, uint32_t *bad)
{
    if (!g_shm) { errno = ENODEV; return -1; }
    if (n > MDCU_TAG_MAX) { if (bad) *bad = MDCU_TAG_MAX; errno = E2BIG; return -1; }
    if (n && !tags) { errno = EINVAL; return -1; }

    for (uint32_t i = 0; i < n; i++) {
        if (!desc_ok(&tags[i])) { if (bad) *bad = i; errno = EINVAL; return -1; }
        for (uint32_t j = 0; j < i; j++)
            if (!strcmp(tags[i].id, tags[j].id)) { if (bad) *bad = i; errno = EEXIST; return -1; }
    }

    /* Only one publisher, and one publish at a time in it. */
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;
    static mdcu_tag_slot_t next[MDCU_TAG_MAX];
    pthread_mutex_lock(&one);

    memset(next, 0, sizeof(next[0]) * n);
    for (uint32_t i = 0; i < n; i++) {
        mdcu_tag_desc_t *d = &next[i].d;
        *d = tags[i];
        /* strncpy semantics: no stray bytes after the NUL in shared memory */
        strncpy(d->id,     tags[i].id,     sizeof(d->id));
        strncpy(d->label,  tags[i].label,  sizeof(d->label));
        strncpy(d->unit,   tags[i].unit,   sizeof(d->unit));
        strncpy(d->source, tags[i].source, sizeof(d->source));
        next[i].fp = fingerprint(d);
    }

    if (wr_begin() != 0) {
        int e = errno;
        pthread_mutex_unlock(&one);
        errno = e;
        return -1;
    }
    /* Carry the status of unchanged tags over. Fingerprints only change here,
     * but the status is live, so this has to be inside the lock. */
    uint32_t old_n = g_shm->tag_n <= MDCU_TAG_MAX ? g_shm->tag_n : 0;
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t k = 0; k < old_n; k++) {
            uint32_t j = (i + k) % old_n;            /* usually the same slot */
            const mdcu_tag_slot_t *o = &g_shm->tag[j];
            if (o->fp != next[i].fp) continue;
            next[i].good_ms = o->good_ms;
            next[i].errors  = o->errors;
            next[i].state   = o->state;
            next[i].reason  = o->reason;
            break;
        }
    /* If we die in here the table is empty, never half old and half new. */
    g_shm->tag_n = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    memcpy(g_shm->tag, next, sizeof(next[0]) * n);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_shm->tag_n = n;
    if (++g_shm->tag_gen == 0) g_shm->tag_gen = 1;
    wr_end();

    pthread_mutex_unlock(&one);
    return 0;
}

/* ===== lookup ========================================================== */

uint32_t mdcu_tag_generation(void)
{
    return g_shm ? __atomic_load_n(&g_shm->tag_gen, __ATOMIC_ACQUIRE) : 0;
}

uint32_t mdcu_tag_count(void)
{
    return g_shm ? __atomic_load_n(&g_shm->tag_n, __ATOMIC_ACQUIRE) : 0;
}

/* Is `r` a live handle? Call inside a read or write section. */
static int ref_live(const mdcu_tag_ref_t *r)
{
    return r->slot < MDCU_TAG_MAX && r->slot < g_shm->tag_n &&
           r->fp != 0 && g_shm->tag[r->slot].fp == r->fp;
}

int mdcu_tag_find(const char *id, mdcu_tag_ref_t *ref)
{
    if (!g_shm) { errno = ENODEV; return -1; }
    if (!id || !ref || strnlen(id, MDCU_TAG_ID_LEN) >= MDCU_TAG_ID_LEN) {
        errno = EINVAL; return -1;
    }
    int found;
    rd_t r = {0};
    do {
        rd_begin(&r);
        found = 0;
        uint32_t n = g_shm->tag_n <= MDCU_TAG_MAX ? g_shm->tag_n : 0;
        for (uint32_t i = 0; i < n; i++)
            if (!strncmp(g_shm->tag[i].d.id, id, MDCU_TAG_ID_LEN)) {
                ref->slot = i;
                ref->fp   = g_shm->tag[i].fp;
                found = 1;
                break;
            }
    } while (rd_retry(&r));
    if (r.failed) return -1;
    if (!found) { errno = ENOENT; return -1; }
    return 0;
}

int mdcu_tag_at(uint32_t index, mdcu_tag_ref_t *ref)
{
    if (!g_shm) { errno = ENODEV; return -1; }
    if (!ref) { errno = EINVAL; return -1; }
    int found;
    rd_t r = {0};
    do {
        rd_begin(&r);
        found = index < MDCU_TAG_MAX && index < g_shm->tag_n;
        ref->slot = index;
        ref->fp   = found ? g_shm->tag[index].fp : 0;
    } while (rd_retry(&r));
    if (r.failed) return -1;
    if (!found) { errno = ENOENT; return -1; }
    return 0;
}

int mdcu_tag_desc(const mdcu_tag_ref_t *ref, mdcu_tag_desc_t *out)
{
    if (!g_shm) { errno = ENODEV; return -1; }
    if (!ref || !out) { errno = EINVAL; return -1; }
    int live;
    rd_t r = {0};
    do {
        rd_begin(&r);
        live = ref_live(ref);
        if (live) memcpy(out, &g_shm->tag[ref->slot].d, sizeof(*out));
    } while (rd_retry(&r));
    if (r.failed) return -1;
    if (!live) { errno = ESTALE; return -1; }
    return 0;
}

int mdcu_tag_match(const char *source, uint32_t origin, uint32_t address,
                   mdcu_tag_type_t type, uint32_t from, mdcu_tag_ref_t *ref)
{
    if (!g_shm) { errno = ENODEV; return -1; }
    if (!source || !ref) { errno = EINVAL; return -1; }
    int found;
    rd_t r = {0};
    do {
        rd_begin(&r);
        found = 0;
        uint32_t n = g_shm->tag_n <= MDCU_TAG_MAX ? g_shm->tag_n : 0;
        for (uint32_t i = from; i < n; i++) {
            const mdcu_tag_desc_t *d = &g_shm->tag[i].d;
            if (d->origin == origin && d->address == address && d->type == (uint8_t)type &&
                !strncmp(d->source, source, MDCU_TAG_SOURCE_LEN)) {
                ref->slot = i;
                ref->fp   = g_shm->tag[i].fp;
                found = 1;
                break;
            }
        }
    } while (rd_retry(&r));
    if (r.failed) return -1;
    if (!found) { errno = ENOENT; return -1; }
    return 0;
}

/* ===== values ========================================================== */

int mdcu_tag_read(const mdcu_tag_ref_t *ref, uint16_t index, mdcu_tag_val_t *out)
{
    if (!g_shm) { errno = ENODEV; return -1; }
    if (!ref || !out) { errno = EINVAL; return -1; }

    mdcu_tag_slot_t s;
    uint16_t w[MDCU_TAG_STR_WORDS];
    uint32_t ew = 0;
    int live, in_range;
    rd_t r = {0};
    do {
        rd_begin(&r);
        in_range = 0;
        live = ref_live(ref);
        if (!live) continue;
        memcpy(&s, &g_shm->tag[ref->slot], sizeof(s));
        ew = mdcu_tag_elem_words(&s.d);
        in_range = index < s.d.count;
        /* s may be torn until rd_retry() says otherwise: check before use */
        uint64_t at = (uint64_t)s.d.address + (uint64_t)index * ew;
        if (in_range && ew <= MDCU_TAG_STR_WORDS && at + ew <= MDCU_POOL_REGS)
            for (uint32_t i = 0; i < ew; i++)
                w[i] = __atomic_load_n(&g_shm->regs[at + i], __ATOMIC_RELAXED);
    } while (rd_retry(&r));
    if (r.failed) return -1;
    if (!live) { errno = ESTALE; return -1; }
    if (!in_range) { errno = ERANGE; return -1; }

    memset(out, 0, sizeof(*out));
    out->type = (mdcu_tag_type_t)s.d.type;

    uint64_t u = 0;
    if (out->type == MDCU_TT_STR) {
        size_t k = 0;
        for (uint32_t i = 0; i < ew; i++) {
            out->str[k++] = (char)(w[i] & 0xFF);
            out->str[k++] = (char)(w[i] >> 8);
        }
        out->str[strnlen(out->str, k)] = '\0';
    } else {
        for (uint32_t i = 0; i < ew; i++) u |= (uint64_t)w[i] << (16 * i);
    }

    double raw = 0;
    switch (out->type) {
    case MDCU_TT_BOOL: out->raw.u = u != 0;                 raw = (double)out->raw.u; break;
    case MDCU_TT_U16: case MDCU_TT_U32:
    case MDCU_TT_U64:  out->raw.u = u;                      raw = (double)u;          break;
    case MDCU_TT_I16:  out->raw.i = (int16_t)u;             raw = (double)out->raw.i; break;
    case MDCU_TT_I32:  out->raw.i = (int32_t)(uint32_t)u;   raw = (double)out->raw.i; break;
    case MDCU_TT_I64:  out->raw.i = (int64_t)u;             raw = (double)out->raw.i; break;
    case MDCU_TT_F32: {
        uint32_t b = (uint32_t)u; float f;
        memcpy(&f, &b, sizeof(f));
        out->raw.f = raw = (double)f;
        break;
    }
    case MDCU_TT_F64: memcpy(&raw, &u, sizeof(raw)); out->raw.f = raw; break;
    case MDCU_TT_STR: break;
    }
    if (out->type != MDCU_TT_STR)
        out->value = raw * s.d.scale + s.d.offset;

    /* now >= good_ms except when the value was stored after we read the clock */
    uint64_t now = mono_ms();
    uint64_t age = now > s.good_ms ? now - s.good_ms : 0;
    out->age_ms = s.good_ms == 0 ? MDCU_TAG_NEVER
                : age >= MDCU_TAG_NEVER ? MDCU_TAG_NEVER - 1U : (uint32_t)age;
    out->errors = s.errors;
    switch (s.state) {
    case TS_GOOD:
        out->quality = age > s.d.stale_ms ? MDCU_Q_STALE : MDCU_Q_GOOD;
        break;
    case TS_BAD:
        out->quality = MDCU_Q_BAD;
        out->reason  = (mdcu_reason_t)s.reason;
        break;
    default:
        out->quality = MDCU_Q_WAITING;
    }
    if (!isfinite(out->value)) {          /* NaN/Inf from the device, or overflow */
        out->value = 0;
        if (out->quality == MDCU_Q_GOOD || out->quality == MDCU_Q_STALE) {
            out->quality = MDCU_Q_BAD;
            out->reason  = MDCU_R_OUT_OF_RANGE;
        }
    }
    return 0;
}

int mdcu_tag_write(const mdcu_tag_ref_t *ref, const uint16_t *words, uint32_t n)
{
    if (!g_shm) { errno = ENODEV; return -1; }
    if (!ref || !words) { errno = EINVAL; return -1; }
    uint64_t now = mono_ms();
    if (wr_begin() != 0) return -1;

    int e = 0;
    if (!ref_live(ref)) {
        e = ESTALE;
    } else {
        mdcu_tag_slot_t *s = &g_shm->tag[ref->slot];
        if (n != mdcu_tag_words(&s->d) ||
            (uint64_t)s->d.address + n > MDCU_POOL_REGS) {
            e = EINVAL;
        } else {
            /* Not good until complete: if we are killed in between, the half
             * written value must not be shown as good, nor later as the last
             * good one (good_ms = 0: there is none). */
            s->state   = TS_BAD;
            s->reason  = MDCU_R_INTERRUPTED;
            s->good_ms = 0;
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            for (uint32_t i = 0; i < n; i++)
                __atomic_store_n(&g_shm->regs[s->d.address + i], words[i], __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            s->good_ms = now ? now : 1;
            s->reason  = MDCU_R_NONE;
            s->state   = TS_GOOD;
        }
    }
    wr_end();
    if (e) { errno = e; return -1; }
    return 0;
}

int mdcu_tag_fail(const mdcu_tag_ref_t *ref, mdcu_reason_t reason)
{
    if (!g_shm) { errno = ENODEV; return -1; }
    if (!ref || reason == MDCU_R_NONE) { errno = EINVAL; return -1; }
    if (wr_begin() != 0) return -1;
    int live = ref_live(ref);
    if (live) {
        mdcu_tag_slot_t *s = &g_shm->tag[ref->slot];
        s->reason = (uint16_t)reason;
        s->state  = TS_BAD;
        s->errors++;
    }
    wr_end();
    if (!live) { errno = ESTALE; return -1; }
    return 0;
}

/* ===== names =========================================================== */

const char *mdcu_tag_type_name(mdcu_tag_type_t t)
{
    static const char *const k[] = { "bool", "u16", "i16", "u32", "i32",
                                     "u64", "i64", "f32", "f64", "string" };
    return (unsigned)t < sizeof(k) / sizeof(k[0]) ? k[t] : "?";
}
const char *mdcu_quality_name(mdcu_quality_t q)
{
    static const char *const k[] = { "waiting", "good", "stale", "bad" };
    return (unsigned)q < sizeof(k) / sizeof(k[0]) ? k[q] : "?";
}
const char *mdcu_reason_name(mdcu_reason_t r)
{
    static const char *const k[] = { "", "no-connection", "rejected", "bad-type",
                                     "out-of-range", "interrupted" };
    return (unsigned)r < sizeof(k) / sizeof(k[0]) ? k[r] : "?";
}
int mdcu_quality_code(mdcu_quality_t q)
{
    return q == MDCU_Q_GOOD ? 192 : q == MDCU_Q_STALE ? 500 : 0;
}
