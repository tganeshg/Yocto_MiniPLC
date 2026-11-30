/*
 * Moves values between the register pool and the scan thread's images, every
 * 20 ms. This thread may wait for the pool lock; the scan thread never does.
 */
#define _GNU_SOURCE
#include "plc_runtime.h"

#include <mdcu_pool.h>
#include <mdcu_tag.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define PERIOD_NS   20000000LL
#define REFRESH_NS  1000000000LL   /* unchanged outputs are written again this often */

typedef struct { mdcu_tag_ref_t ref; uint32_t gen; bool ok; } cache_t;

static struct {
    const rt_prog_t *of;           /* program the caches belong to */
    cache_t    tag[PLC_MAX_BINDS];
    plc_cell_t sent[PLC_MAX_BINDS];
    bool       has[PLC_MAX_BINDS];
} g;

static bool lookup(cache_t *c, const char *id)
{
    uint32_t gen = mdcu_tag_generation();
    if (c->gen != gen || !c->ok) {
        c->gen = gen;
        c->ok = mdcu_tag_find(id, &c->ref) == 0;
    }
    return c->ok;
}

static void read_tag(const plc_bind_t *b, cache_t *c, rt_in_t *out)
{
    mdcu_tag_val_t v;
    out->good = 0;
    if (!lookup(c, b->id)) return;
    if (mdcu_tag_read(&c->ref, 0, &v) != 0) { c->ok = false; return; }
    if (v.quality != MDCU_Q_GOOD) return;
    if (plc_type_is_float((plc_type_t)b->type)) out->v.f = v.value;
    else switch (v.type) {
    case MDCU_TT_I16: case MDCU_TT_I32: case MDCU_TT_I64: out->v.i = v.raw.i; break;
    case MDCU_TT_F32: case MDCU_TT_F64: return;          /* type changed since the program was made */
    case MDCU_TT_BOOL: out->v.i = v.raw.u != 0; break;
    default: out->v.i = (int64_t)v.raw.u; break;
    }
    /* A changed scale would give another type than the program was checked with. */
    if (!plc_type_is_float((plc_type_t)b->type) && v.type != MDCU_TT_BOOL &&
        v.value != (v.type == MDCU_TT_I16 || v.type == MDCU_TT_I32 || v.type == MDCU_TT_I64 ? (double)v.raw.i : (double)v.raw.u))
        return;
    out->good = 1;
}

static void read_reg(const plc_bind_t *b, rt_in_t *out)
{
    out->good = 1;
    switch (b->type) {
    case PLC_T_BOOL:  out->v.i = mdcu_get_u16(b->addr) != 0; break;
    case PLC_T_INT:   out->v.i = mdcu_get_i16(b->addr); break;
    case PLC_T_UINT:  out->v.i = mdcu_get_u16(b->addr); break;
    case PLC_T_DINT:  out->v.i = mdcu_get_i32(b->addr); break;
    case PLC_T_UDINT: out->v.i = mdcu_get_u32(b->addr); break;
    case PLC_T_LINT:  out->v.i = mdcu_get_i64(b->addr); break;
    case PLC_T_REAL:  out->v.f = (double)mdcu_get_f32(b->addr); break;
    case PLC_T_LREAL: out->v.f = mdcu_get_f64(b->addr); break;
    default:          out->v.i = 0; break;
    }
    if (plc_type_is_float((plc_type_t)b->type) && out->v.f != out->v.f) out->v.f = 0;
}

static unsigned words_of(plc_cell_t v, int type, uint16_t w[4])
{
    uint64_t u = (uint64_t)v.i;
    unsigned n = 1;
    if (type == PLC_T_REAL) { float f = (float)v.f; uint32_t x; memcpy(&x, &f, 4); u = x; n = 2; }
    else if (type == PLC_T_DINT || type == PLC_T_UDINT || type == PLC_T_TIME) n = 2;
    else if (type == PLC_T_LINT || type == PLC_T_LREAL) n = 4;
    for (unsigned i = 0; i < n; i++) w[i] = (uint16_t)(u >> (16 * i));
    return n;
}

static void fill_inputs(const rt_prog_t *p, rt_in_t *in, cache_t *cache)
{
    for (uint32_t i = 0; i < p->x.img.hdr.n_binds; i++) {
        const plc_bind_t *b = &p->x.img.binds[i];
        if (b->kind == PLC_B_TAG_IN) read_tag(b, &cache[i], &in[i]);
        else if (b->kind == PLC_B_REG_IN) read_reg(b, &in[i]);
    }
}

void rt_exchange_fill(rt_prog_t *p)
{
    static cache_t c[PLC_MAX_BINDS];
    memset(c, 0, sizeof(c));
    fill_inputs(p, p->in[p->sin.w], c);
    rt_publish(&p->sin);
}

/* Status and I/O as tags. */
typedef struct { const char *id; int type; cache_t c; plc_cell_t sent; int64_t at; } own_t;
static own_t k_own[] = {
    { .id = "io.di1" }, { .id = "io.di2" }, { .id = "io.di3" }, { .id = "io.di4" },
    { .id = "io.do1" }, { .id = "io.do2" }, { .id = "io.do3" }, { .id = "io.do4" },
    { .id = "plc.state", .type = PLC_T_UINT }, { .id = "plc.running" },
    { .id = "plc.scan_us", .type = PLC_T_UDINT }, { .id = "plc.scan_max_us", .type = PLC_T_UDINT },
    { .id = "plc.late_max_us", .type = PLC_T_UDINT }, { .id = "plc.missed", .type = PLC_T_UDINT },
    { .id = "plc.math_errors", .type = PLC_T_UDINT },
};

static void own_tags(int64_t now, bool slow)
{
    plc_status_t st;
    uint32_t di = atomic_load(&rt.di), dout = atomic_load(&rt.dout);
    if (!plc_shm_status(rt.shm, &st)) return;
    const int64_t v[] = {
        di & 1, (di >> 1) & 1, (di >> 2) & 1, (di >> 3) & 1, dout & 1, (dout >> 1) & 1, (dout >> 2) & 1, (dout >> 3) & 1,
        st.state, st.state == PLC_RUN, st.scan_us, st.scan_max_us, st.late_max_us, (int64_t)(st.missed & 0xFFFFFFFFu), st.math_errors,
    };
    for (size_t i = 0; i < sizeof(k_own) / sizeof(k_own[0]); i++) {
        own_t *o = &k_own[i];
        bool io = i < 8;
        if (io && !rt.gpio_ok) continue;                     /* never written: quality stays "waiting" */
        if (!(o->sent.i != v[i] && (io || i < 10)) && !(slow && now - o->at >= REFRESH_NS)) continue;
        uint16_t w[4];
        unsigned n = words_of((plc_cell_t){ .i = v[i] }, o->type, w);
        if (!lookup(&o->c, o->id)) continue;
        if (mdcu_tag_write(&o->c.ref, w, n) != 0) { o->c.ok = false; continue; }
        o->sent.i = v[i];
        o->at = now;
    }
}

static void write_outputs(const rt_prog_t *p, const plc_cell_t *out, bool refresh)
{
    for (uint32_t i = 0; i < p->x.img.hdr.n_binds; i++) {
        const plc_bind_t *b = &p->x.img.binds[i];
        if (b->kind != PLC_B_TAG_OUT && b->kind != PLC_B_REG_OUT) continue;
        if (g.has[i] && !refresh && g.sent[i].i == out[i].i) continue;
        uint16_t w[4];
        unsigned n = words_of(out[i], b->type, w);
        int rc;
        if (b->kind == PLC_B_REG_OUT) rc = mdcu_write_block(b->addr, w, n);
        else {
            if (!lookup(&g.tag[i], b->id)) continue;
            rc = mdcu_tag_write(&g.tag[i].ref, w, n);
            if (rc != 0) g.tag[i].ok = false;
        }
        if (rc == 0) { g.sent[i] = out[i]; g.has[i] = true; }
    }
}

void *rt_exchange_thread(void *arg)
{
    (void)arg;
    int64_t due = rt_now_ns(), refreshed = 0;
    while (!rt_quit) {
        due += PERIOD_NS;
        int64_t now = rt_now_ns();
        if (due < now) due = now;
        struct timespec t = { due / 1000000000LL, due % 1000000000LL };
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL);

        now = rt_now_ns();
        bool refresh = now - refreshed >= REFRESH_NS;
        rt_prog_t *p = atomic_load_explicit(&rt.cur, memory_order_acquire);
        if (mdcu_pool_is_open()) {
            if (p) {
                if (g.of != p) { memset(&g, 0, sizeof(g)); g.of = p; }
                rt_in_t *in = p->in[p->sin.w];
                fill_inputs(p, in, g.tag);
                rt_publish(&p->sin);
                uint32_t r = rt_take(&p->sout);
                if (atomic_load(&rt.state) == PLC_RUN && p->x.scans) write_outputs(p, p->out[r], refresh);
            }
            own_tags(now, true);
        }
        if (refresh) refreshed = now;
        atomic_fetch_add(&rt.exchanges, 1);
    }
    return NULL;
}

void rt_exchange_init(void)
{
    memset(&g, 0, sizeof(g));
}
