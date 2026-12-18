/*
 * The scan thread: the only code with a deadline. No locks, files, allocation or
 * logging here; the only system calls are the clock and the GPIO lines.
 */
#define _GNU_SOURCE
#include "plc_runtime.h"
#include "plc_io.h"

#include <errno.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SNAP_CHUNK    1024U        /* cells copied per cycle for the online view */
#define SNAP_PAUSE_NS 80000000LL   /* between two copies */

int64_t rt_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

void rt_publish(rt_swap_t *s)
{
    s->w = atomic_exchange_explicit(&s->mid, s->w | 4u, memory_order_acq_rel) & 3u;
}
uint32_t rt_take(rt_swap_t *s)
{
    if (atomic_load_explicit(&s->mid, memory_order_relaxed) & 4u)
        s->r = atomic_exchange_explicit(&s->mid, s->r, memory_order_acq_rel) & 3u;
    return s->r;
}

/* The scan thread works on its own copy; the shared one is a seqlock. */
static plc_status_t st;

static void publish_status(void)
{
    plc_shm_t *s = rt.shm;
    uint32_t q = atomic_load_explicit(&s->seq, memory_order_relaxed);
    if (q & 1) q++;                               /* left over from a crash */
    atomic_store_explicit(&s->seq, q + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    s->st = st;
    atomic_store_explicit(&s->seq, q + 2, memory_order_release);
}

static void snapshot(const rt_prog_t *p, int64_t now)
{
    static uint32_t done_req, at;
    static int64_t last;
    static const rt_prog_t *of;
    plc_shm_t *s = rt.shm;
    if (at == 0 || of != p) {
        uint32_t req = atomic_load_explicit(&s->snap_req, memory_order_relaxed);
        uint32_t q = atomic_load_explicit(&s->snap_seq, memory_order_relaxed);
        if (at == 0 && (req == done_req || now - last < SNAP_PAUSE_NS)) return;
        done_req = req;
        at = 0;
        of = p;
        if (!(q & 1)) atomic_store_explicit(&s->snap_seq, q + 1, memory_order_relaxed);
        atomic_thread_fence(memory_order_release);
        s->snap_n = p ? p->x.img.hdr.n_cells : 0;
        s->snap_crc = p ? p->x.img.hdr.crc : 0;
    }
    uint32_t n = s->snap_n - at < SNAP_CHUNK ? s->snap_n - at : SNAP_CHUNK;
    if (p && n) memcpy(&s->snap[at], &p->x.cell[at], n * sizeof(plc_cell_t));
    at += n;
    if (at < s->snap_n) return;
    at = 0;
    last = now;
    atomic_store_explicit(&s->snap_seq, (atomic_load_explicit(&s->snap_seq, memory_order_relaxed) | 1u) + 1u,
                          memory_order_release);
}

static uint32_t safe_out(const rt_prog_t *p, uint32_t now_out)
{
    uint32_t v = 0;
    for (unsigned i = 0; p && i < PLC_DO_COUNT; i++)
        if (p->x.img.hdr.safe_hold[i]) v |= now_out & (1u << i);
    return v;
}

static void set_fault(const rt_prog_t *p, plc_fault_t f)
{
    st.fault = f;
    st.fault_prog[0] = '\0';
    st.fault_line = 0;
    if (p && (f == PLC_FAULT_INDEX || f == PLC_FAULT_LOOP) && p->x.fault_pc < p->x.img.hdr.n_instr) {
        const plc_line_t *l = &p->x.img.lines[p->x.fault_pc];
        if (l->prog < p->x.img.hdr.n_progs) memcpy(st.fault_prog, p->x.img.progs[l->prog].name, PLC_NAME_LEN);
        st.fault_line = l->line;
    }
    atomic_store(&rt.state, PLC_FAULT);
    atomic_store(&rt.want, PLC_STOP);
}

static void run_program(rt_prog_t *p, uint32_t di, uint32_t *dout, int64_t now)
{
    plc_exec_t *x = &p->x;
    const rt_in_t *in = p->in[rt_take(&p->sin)];
    for (uint32_t i = 0; i < x->img.hdr.n_binds; i++) {
        const plc_bind_t *b = &x->img.binds[i];
        switch (b->kind) {
        case PLC_B_DI:     x->cell[b->cell].i = (di >> b->addr) & 1u; break;
        case PLC_B_REG_IN: x->cell[b->cell] = in[i].v; break;
        case PLC_B_TAG_IN: plc_exec_input(x, b, in[i].v, in[i].good != 0); break;
        default: break;
        }
    }
    plc_fault_t f = plc_exec_scan(x, now / 1000000);
    if (f != PLC_FAULT_NONE) { set_fault(p, f); return; }
    plc_cell_t *out = p->out[p->sout.w];
    uint32_t v = 0;
    for (uint32_t i = 0; i < x->img.hdr.n_binds; i++) {
        const plc_bind_t *b = &x->img.binds[i];
        if (b->kind == PLC_B_DO) v |= (x->cell[b->cell].i ? 1u : 0u) << b->addr;
        else if (b->kind == PLC_B_TAG_OUT || b->kind == PLC_B_REG_OUT) out[i] = x->cell[b->cell];
    }
    rt_publish(&p->sout);
    *dout = v;
}

static void take_pending(void)
{
    if (atomic_load_explicit(&rt.retired, memory_order_acquire)) return;    /* control is still busy with the last one */
    rt_prog_t *n = atomic_exchange(&rt.pending, NULL);
    if (!n) return;
    rt_prog_t *old = atomic_load(&rt.cur);
    if (old && n->moves && atomic_load(&rt.state) == PLC_RUN)
        plc_exec_apply_moves(old->x.cell, n->x.cell, n->moves, n->n_moves);
    atomic_store(&rt.cur, n);
    atomic_store(&rt.retired, old ? old : n);     /* n = "nothing to free", see control */
    atomic_store(&rt.cycle_us, n->x.img.hdr.cycle_us);
    uint32_t hold = 0;
    for (unsigned i = 0; i < PLC_DO_COUNT; i++) hold |= (n->x.img.hdr.safe_hold[i] ? 1u : 0u) << i;
    atomic_store(&rt.shm->safe_hold, hold);
}

/* A value set from outside (rt_set_t): a few loads when there is none. */
static void take_set(rt_prog_t *p)
{
    uint32_t req = atomic_load_explicit(&rt.set_req, memory_order_acquire);
    if (req == atomic_load_explicit(&rt.set_done, memory_order_relaxed)) return;
    if (rt.set.p == p) {
        rt.set.old = p->x.cell[rt.set.cell];
        p->x.cell[rt.set.cell] = rt.set.v;
    } else {
        rt.set.p = NULL;
    }
    atomic_store_explicit(&rt.set_done, req, memory_order_release);
}

static void handle_requests(rt_prog_t *p)
{
    if (atomic_exchange(&rt.want_reset, 0) && atomic_load(&rt.state) == PLC_FAULT) {
        atomic_store(&rt.state, PLC_STOP);
        st.fault = PLC_FAULT_NONE;
        st.fault_prog[0] = '\0';
        st.fault_line = 0;
    }
    if (atomic_exchange(&rt.clear_stats, 0)) {
        st.missed = 0;
        st.scan_max_us = st.late_max_us = 0;
        st.math_errors = 0;
        st.cycles = 0;
        memset(st.late_hist, 0, sizeof(st.late_hist));
        if (p) p->x.math_errors = 0;
    }
    uint32_t want = atomic_load(&rt.want), s = atomic_load(&rt.state);
    if (want == PLC_RUN && s == PLC_STOP && p) {
        plc_exec_restart(&p->x);
        atomic_store(&rt.state, PLC_RUN);
    } else if (want == PLC_STOP && s == PLC_RUN) {
        atomic_store(&rt.state, PLC_STOP);
    }
}

void *rt_scan_thread(void *arg)
{
    (void)arg;
    static const uint32_t lim[PLC_LATE_BUCKETS - 1] = { 100, 200, 300, 500, 1000, 2000, 5000 };
    uint32_t dout = 0, written = 0, since_write = 1000;
    int64_t due;

    memset(&st, 0, sizeof(st));
    st.crashes = rt.shm->st.crashes;
    st.gpio_ok = rt.gpio_ok;
    st.realtime = rt.realtime;
    if (rt.start_fault) set_fault(NULL, rt.start_fault);
    due = rt_now_ns() + (int64_t)atomic_load(&rt.cycle_us) * 1000;

    while (!rt_quit) {
        struct timespec t = { due / 1000000000LL, due % 1000000000LL };
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR && !rt_quit) { }
        int64_t t0 = rt_now_ns();
        int64_t cycle = (int64_t)atomic_load_explicit(&rt.cycle_us, memory_order_relaxed) * 1000;
        uint32_t late = t0 > due ? (uint32_t)((t0 - due) / 1000) : 0;

        take_pending();
        rt_prog_t *p = atomic_load_explicit(&rt.cur, memory_order_relaxed);
        handle_requests(p);

        uint32_t di = 0;
        if (rt.gpio_ok && plc_io_read(&di) != 0) {
            if (atomic_load(&rt.state) == PLC_RUN) set_fault(p, PLC_FAULT_IO);
        }
        bool running = atomic_load(&rt.state) == PLC_RUN && p;
        if (running) {
            take_set(p);
            run_program(p, di, &dout, t0);
        }
        if (atomic_load(&rt.state) != PLC_RUN) dout = safe_out(p, dout);
        if (rt.gpio_ok && (dout != written || ++since_write >= 100)) {
            if (plc_io_write(dout) == 0) { written = dout; since_write = 0; }
            else if (running) set_fault(p, PLC_FAULT_IO);
        }
        snapshot(p, t0);

        int64_t t1 = rt_now_ns();
        uint32_t us = (uint32_t)((t1 - t0) / 1000);
        if (running && (int64_t)us * 1000 > 3 * cycle) set_fault(p, PLC_FAULT_WATCHDOG);
        atomic_store_explicit(&rt.di, di, memory_order_relaxed);
        atomic_store_explicit(&rt.dout, dout, memory_order_relaxed);
        atomic_store_explicit(&rt.beat_ns, t1, memory_order_release);

        st.state = atomic_load(&rt.state);
        st.image_crc = p ? p->x.img.hdr.crc : 0;
        st.cycle_us = (uint32_t)(cycle / 1000);
        st.cycles++;
        st.scans = p ? p->x.scans : 0;
        st.math_errors = p ? p->x.math_errors : 0;
        st.scan_us = us;
        st.scan_avg_us = st.scan_avg_us ? (st.scan_avg_us * 15 + us) / 16 : us;
        if (us > st.scan_max_us) st.scan_max_us = us;
        st.late_us = late;
        if (late > st.late_max_us) st.late_max_us = late;
        unsigned b = 0;
        while (b < PLC_LATE_BUCKETS - 1 && late >= lim[b]) b++;
        st.late_hist[b]++;
        st.di = di;
        st.dout = dout;
        st.beat_ns = t1;

        due += cycle;
        while (due <= t1) { due += cycle; st.missed++; }
        publish_status();
    }
    /* clean stop */
    rt_prog_t *p = atomic_load(&rt.cur);
    dout = safe_out(p, dout);
    if (rt.gpio_ok) (void)plc_io_write(dout);
    st.state = PLC_STOP;
    st.dout = dout;
    publish_status();
    return NULL;
}

/* Higher priority than the scan: if the scan stops coming round, outputs go safe
 * and the worker ends, so that the supervisor starts a fresh one in FAULT. */
void *rt_monitor_thread(void *arg)
{
    (void)arg;
    while (!rt_quit) {
        int64_t cycle = (int64_t)atomic_load(&rt.cycle_us) * 1000;
        int64_t limit = 3 * cycle < 100000000LL ? 100000000LL : 3 * cycle;
        struct timespec t = { cycle / 1000000000LL, cycle % 1000000000LL };
        clock_nanosleep(CLOCK_MONOTONIC, 0, &t, NULL);
        int64_t beat = atomic_load_explicit(&rt.beat_ns, memory_order_acquire);
        if (beat && rt_now_ns() - beat > limit && !rt_quit) {
            if (rt.gpio_ok) (void)plc_io_write(atomic_load(&rt.dout) & atomic_load(&rt.shm->safe_hold));
            _exit(EXIT_WATCHDOG);
        }
    }
    return NULL;
}
