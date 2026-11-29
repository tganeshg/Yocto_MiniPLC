/**
 * @file mdcu_pool.c
 * @brief Implementation of libmdcu-pool — see mdcu_pool.h.
 */
#define _GNU_SOURCE
#include "mdcu_pool.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define MDCU_MAGIC      0x4D444355U   /* 'MDCU' */
#define MDCU_VERSION    0x00020000U   /* major.minor */

/* Lock-free attempts before a reader takes the lock instead of spinning. */
#define MDCU_READ_TRIES 64
/* Longest wait for the lock. A writer holds it for microseconds; only one that
 * is stopped (SIGSTOP, debugger) in the middle of a write gets near this. */
#define MDCU_LOCK_MS    100

/* On-shm layout.  If this struct changes, bump MDCU_VERSION *and* the number in
 * MDCU_SHM_NAME, so binaries built for different layouts never share a segment. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t n_regs;
    uint32_t pool_bytes;
    uint32_t seq;            /* global seqlock for multi-word ops; odd = busy */
    uint32_t _rsv[3];
    union {                  /* one writer at a time, across all processes */
        pthread_mutex_t m;
        uint8_t         pad[96];   /* fixed size; regs[] stays 32-byte aligned */
    } lock;
    uint16_t regs[MDCU_POOL_REGS];
} mdcu_shm_t;

static mdcu_shm_t *g_shm = NULL;
static int         g_fd  = -1;

/* ===== locking for multi-word reads/writes =============================
 *
 * Writers are serialised by a process-shared mutex and bump `seq` around the
 * write (odd while busy). Readers normally take no lock: they retry until `seq`
 * is even and unchanged. The mutex is:
 *   robust   - if its owner dies, the next locker gets EOWNERDEAD and repairs
 *              `seq`, which the dead writer may have left odd;
 *   PI       - a low-priority writer holding it cannot stall an RT reader.
 * A reader that keeps losing takes the mutex once, so it can never spin for
 * ever. The value a dead writer left half-written stays so until the next
 * write to it.
 */
static int pool_lock(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);      /* not REALTIME: NTP steps the clock */
    t.tv_nsec += MDCU_LOCK_MS * 1000000L;
    if (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }

    int rc = pthread_mutex_clocklock(&g_shm->lock.m, CLOCK_MONOTONIC, &t);
    if (rc == EOWNERDEAD) {
        uint32_t s = __atomic_load_n(&g_shm->seq, __ATOMIC_RELAXED);
        if (s & 1U)
            __atomic_store_n(&g_shm->seq, s + 1U, __ATOMIC_RELEASE);
        rc = pthread_mutex_consistent(&g_shm->lock.m);
    }
    if (rc != 0) { errno = rc; return -1; }
    return 0;
}
static void pool_unlock(void) { (void)pthread_mutex_unlock(&g_shm->lock.m); }

/* Reader state; zero-initialise, then:  do { rd_begin(); ... } while (rd_retry()); */
typedef struct {
    uint32_t seq;
    int      tries;
    int      locked;
    int      failed;    /* lock unavailable: the data may be torn (errno set) */
} rd_t;

static inline void rd_begin(rd_t *r)
{
    for (; r->tries < MDCU_READ_TRIES; r->tries++) {
        r->seq = __atomic_load_n(&g_shm->seq, __ATOMIC_ACQUIRE);
        if (!(r->seq & 1U)) return;
    }
    if (pool_lock() == 0) r->locked = 1;
    else                  r->failed = 1;
}
static inline int rd_retry(rd_t *r)
{
    if (r->locked) { pool_unlock(); return 0; }
    if (r->failed) return 0;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_shm->seq, __ATOMIC_RELAXED) == r->seq) return 0;
    r->tries++;
    return 1;
}

/* Returns 0, or -1 with errno set (nothing must be written then). */
static inline int wr_begin(void)
{
    if (pool_lock() != 0) return -1;
    __atomic_store_n(&g_shm->seq, g_shm->seq + 1U, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 0;
}
static inline void wr_end(void)
{
    __atomic_store_n(&g_shm->seq, g_shm->seq + 1U, __ATOMIC_RELEASE);
    pool_unlock();
}

/* ===== lifecycle ====================================================== */
int mdcu_pool_is_open(void) { return g_shm != NULL; }

static int lock_init(pthread_mutex_t *m)
{
    pthread_mutexattr_t a;
    int rc = pthread_mutexattr_init(&a);
    if (rc) return rc;
    if (!(rc = pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED)) &&
        !(rc = pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST)) &&
        !(rc = pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT)))
        rc = pthread_mutex_init(m, &a);
    (void)pthread_mutexattr_destroy(&a);
    return rc;
}

int mdcu_pool_open(void)
{
    if (g_shm) return 0;

    _Static_assert(sizeof(pthread_mutex_t) <= sizeof(g_shm->lock), "lock too big");

    int e = 0;
    int fd = shm_open(MDCU_SHM_NAME, O_RDWR | O_CREAT, 0666);
    if (fd < 0) return -1;

    /* shm_open honours umask; make the segment world-readable for cross-uid use. */
    (void)fchmod(fd, 0666);

    /* One process at a time may create/initialise the segment. The kernel drops
     * this lock if we die here; `magic` is written last, so a half-done
     * initialisation is simply redone by the next process. */
    while (flock(fd, LOCK_EX) != 0)
        if (errno != EINTR) { e = errno; close(fd); errno = e; return -1; }

    struct stat st;
    mdcu_shm_t *p = MAP_FAILED;
    if (fstat(fd, &st) != 0) { e = errno; goto fail; }
    if (st.st_size < (off_t)sizeof(mdcu_shm_t) &&
        ftruncate(fd, sizeof(mdcu_shm_t)) != 0) { e = errno; goto fail; }

    p = mmap(NULL, sizeof(mdcu_shm_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { e = errno; goto fail; }

    if (__atomic_load_n(&p->magic, __ATOMIC_ACQUIRE) != MDCU_MAGIC) {
        memset(p, 0, sizeof(*p));
        if ((e = lock_init(&p->lock.m)) != 0) goto fail;
        p->version    = MDCU_VERSION;
        p->n_regs     = MDCU_POOL_REGS;
        p->pool_bytes = MDCU_POOL_BYTES;
        __atomic_store_n(&p->magic, MDCU_MAGIC, __ATOMIC_RELEASE);
    } else if (p->version != MDCU_VERSION) {
        /* Another layout under our name: other processes may be using it, so
         * refuse rather than wipe it. Cleared by a reboot. */
        e = EPROTO;
        goto fail;
    }

    (void)flock(fd, LOCK_UN);
    g_shm = p;
    g_fd  = fd;
    return 0;

fail:
    if (p != MAP_FAILED) (void)munmap(p, sizeof(*p));
    (void)flock(fd, LOCK_UN);
    close(fd);
    errno = e;
    return -1;
}

void mdcu_pool_close(void)
{
    if (g_shm) { munmap(g_shm, sizeof(*g_shm)); g_shm = NULL; }
    if (g_fd >= 0) { close(g_fd); g_fd = -1; }
}

/* ===== bounds-check helpers ============================================ */
#define BOUNDS_RW(n) do {                                                 \
    if (!g_shm) { errno = ENODEV; return -1; }                            \
    if ((uint64_t)reg + (uint64_t)(n) > (uint64_t)MDCU_POOL_REGS) {       \
        errno = ERANGE; return -1;                                        \
    }                                                                     \
} while (0)

#define BOUNDS_R(n, zero) do {                                            \
    if (!g_shm) { errno = ENODEV; return (zero); }                        \
    if ((uint64_t)reg + (uint64_t)(n) > (uint64_t)MDCU_POOL_REGS) {       \
        errno = ERANGE; return (zero);                                    \
    }                                                                     \
} while (0)

/* ===== single-word reads (no seqlock — single load is atomic) ========= */
bool mdcu_get_bit(uint32_t reg, uint8_t bit)
{
    BOUNDS_R(1, false);
    if (bit > 15) { errno = ERANGE; return false; }
    uint16_t w = __atomic_load_n(&g_shm->regs[reg], __ATOMIC_ACQUIRE);
    return (w >> bit) & 1U;
}
uint8_t mdcu_get_u8(uint32_t reg, uint8_t half)
{
    BOUNDS_R(1, 0);
    if (half > 1) { errno = ERANGE; return 0; }
    uint16_t w = __atomic_load_n(&g_shm->regs[reg], __ATOMIC_ACQUIRE);
    return half ? (uint8_t)(w >> 8) : (uint8_t)(w & 0xFFU);
}
int8_t mdcu_get_i8(uint32_t reg, uint8_t half) {
    return (int8_t)mdcu_get_u8(reg, half);
}
uint16_t mdcu_get_u16(uint32_t reg)
{
    BOUNDS_R(1, 0);
    return __atomic_load_n(&g_shm->regs[reg], __ATOMIC_ACQUIRE);
}
int16_t mdcu_get_i16(uint32_t reg) { return (int16_t)mdcu_get_u16(reg); }

/* ===== multi-word reads (seqlock-protected) =========================== */
uint32_t mdcu_get_u32(uint32_t reg)
{
    BOUNDS_R(2, 0);
    uint32_t lo, hi;
    rd_t r = {0};
    do {
        rd_begin(&r);
        lo = __atomic_load_n(&g_shm->regs[reg],   __ATOMIC_RELAXED);
        hi = __atomic_load_n(&g_shm->regs[reg+1], __ATOMIC_RELAXED);
    } while (rd_retry(&r));
    return ((uint32_t)hi << 16) | (uint32_t)lo;
}
int32_t mdcu_get_i32(uint32_t reg) {
    return (int32_t)mdcu_get_u32(reg);
}
float mdcu_get_f32(uint32_t reg) {
    uint32_t u = mdcu_get_u32(reg);
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}
uint64_t mdcu_get_u64(uint32_t reg)
{
    BOUNDS_R(4, 0);
    uint16_t w[4];
    rd_t r = {0};
    do {
        rd_begin(&r);
        w[0] = __atomic_load_n(&g_shm->regs[reg],   __ATOMIC_RELAXED);
        w[1] = __atomic_load_n(&g_shm->regs[reg+1], __ATOMIC_RELAXED);
        w[2] = __atomic_load_n(&g_shm->regs[reg+2], __ATOMIC_RELAXED);
        w[3] = __atomic_load_n(&g_shm->regs[reg+3], __ATOMIC_RELAXED);
    } while (rd_retry(&r));
    return  ((uint64_t)w[3] << 48) |
            ((uint64_t)w[2] << 32) |
            ((uint64_t)w[1] << 16) |
             (uint64_t)w[0];
}
int64_t mdcu_get_i64(uint32_t reg) {
    return (int64_t)mdcu_get_u64(reg);
}
double mdcu_get_f64(uint32_t reg) {
    uint64_t u = mdcu_get_u64(reg);
    double d;
    memcpy(&d, &u, sizeof(d));
    return d;
}

/* ===== single-word writes ============================================= */
int mdcu_set_bit(uint32_t reg, uint8_t bit, bool v)
{
    BOUNDS_RW(1);
    if (bit > 15) { errno = ERANGE; return -1; }
    uint16_t m = (uint16_t)(1U << bit);
    if (v) __atomic_or_fetch (&g_shm->regs[reg],  m,           __ATOMIC_RELEASE);
    else   __atomic_and_fetch(&g_shm->regs[reg], (uint16_t)~m, __ATOMIC_RELEASE);
    return 0;
}
int mdcu_set_u8(uint32_t reg, uint8_t half, uint8_t v)
{
    BOUNDS_RW(1);
    if (half > 1) { errno = ERANGE; return -1; }
    /* CAS-loop on the containing word to preserve the unchanged byte half. */
    uint16_t old = __atomic_load_n(&g_shm->regs[reg], __ATOMIC_RELAXED);
    uint16_t nw;
    do {
        nw = half
            ? (uint16_t)((old & 0x00FFU) | ((uint16_t)v << 8))
            : (uint16_t)((old & 0xFF00U) |  (uint16_t)v);
    } while (!__atomic_compare_exchange_n(&g_shm->regs[reg], &old, nw, 1,
                                          __ATOMIC_RELEASE, __ATOMIC_RELAXED));
    return 0;
}
int mdcu_set_i8(uint32_t reg, uint8_t half, int8_t v) {
    return mdcu_set_u8(reg, half, (uint8_t)v);
}
int mdcu_set_u16(uint32_t reg, uint16_t v)
{
    BOUNDS_RW(1);
    __atomic_store_n(&g_shm->regs[reg], v, __ATOMIC_RELEASE);
    return 0;
}
int mdcu_set_i16(uint32_t reg, int16_t v) {
    return mdcu_set_u16(reg, (uint16_t)v);
}

/* ===== multi-word writes (seqlock-protected) ========================== */
int mdcu_set_u32(uint32_t reg, uint32_t v)
{
    BOUNDS_RW(2);
    if (wr_begin() != 0) return -1;
    __atomic_store_n(&g_shm->regs[reg],   (uint16_t)( v        & 0xFFFFU), __ATOMIC_RELAXED);
    __atomic_store_n(&g_shm->regs[reg+1], (uint16_t)((v >> 16) & 0xFFFFU), __ATOMIC_RELAXED);
    wr_end();
    return 0;
}
int mdcu_set_i32(uint32_t reg, int32_t v) {
    return mdcu_set_u32(reg, (uint32_t)v);
}
int mdcu_set_f32(uint32_t reg, float v) {
    uint32_t u;
    memcpy(&u, &v, sizeof(u));
    return mdcu_set_u32(reg, u);
}
int mdcu_set_u64(uint32_t reg, uint64_t v)
{
    BOUNDS_RW(4);
    if (wr_begin() != 0) return -1;
    __atomic_store_n(&g_shm->regs[reg],   (uint16_t)( v        & 0xFFFFU), __ATOMIC_RELAXED);
    __atomic_store_n(&g_shm->regs[reg+1], (uint16_t)((v >> 16) & 0xFFFFU), __ATOMIC_RELAXED);
    __atomic_store_n(&g_shm->regs[reg+2], (uint16_t)((v >> 32) & 0xFFFFU), __ATOMIC_RELAXED);
    __atomic_store_n(&g_shm->regs[reg+3], (uint16_t)((v >> 48) & 0xFFFFU), __ATOMIC_RELAXED);
    wr_end();
    return 0;
}
int mdcu_set_i64(uint32_t reg, int64_t v) {
    return mdcu_set_u64(reg, (uint64_t)v);
}
int mdcu_set_f64(uint32_t reg, double v) {
    uint64_t u;
    memcpy(&u, &v, sizeof(u));
    return mdcu_set_u64(reg, u);
}

/* ===== bulk ============================================================ */
int mdcu_read_block(uint32_t reg, uint16_t *dst, uint32_t n)
{
    if (!dst) { errno = EINVAL; return -1; }
    BOUNDS_RW(n);
    if (n == 0) return 0;
    rd_t r = {0};
    do {
        rd_begin(&r);
        for (uint32_t i = 0; i < n; ++i)
            dst[i] = __atomic_load_n(&g_shm->regs[reg+i], __ATOMIC_RELAXED);
    } while (rd_retry(&r));
    return r.failed ? -1 : 0;
}
int mdcu_write_block(uint32_t reg, const uint16_t *src, uint32_t n)
{
    if (!src) { errno = EINVAL; return -1; }
    BOUNDS_RW(n);
    if (n == 0) return 0;
    if (wr_begin() != 0) return -1;
    for (uint32_t i = 0; i < n; ++i)
        __atomic_store_n(&g_shm->regs[reg+i], src[i], __ATOMIC_RELAXED);
    wr_end();
    return 0;
}

/* ===== type-tagged accessors ========================================== */
int mdcu_get(uint32_t reg, uint8_t sub, mdcu_type_t type, mdcu_value_t *out)
{
    if (!out) { errno = EINVAL; return -1; }
    out->type = type;
    switch (type) {
    case MDCU_T_BIT: out->v.b   = mdcu_get_bit(reg, sub); break;
    case MDCU_T_U8:  out->v.u8  = mdcu_get_u8 (reg, sub); break;
    case MDCU_T_I8:  out->v.i8  = mdcu_get_i8 (reg, sub); break;
    case MDCU_T_U16: out->v.u16 = mdcu_get_u16(reg); break;
    case MDCU_T_I16: out->v.i16 = mdcu_get_i16(reg); break;
    case MDCU_T_U32: out->v.u32 = mdcu_get_u32(reg); break;
    case MDCU_T_I32: out->v.i32 = mdcu_get_i32(reg); break;
    case MDCU_T_F32: out->v.f32 = mdcu_get_f32(reg); break;
    case MDCU_T_U64: out->v.u64 = mdcu_get_u64(reg); break;
    case MDCU_T_I64: out->v.i64 = mdcu_get_i64(reg); break;
    case MDCU_T_F64: out->v.f64 = mdcu_get_f64(reg); break;
    default: errno = EINVAL; return -1;
    }
    return 0;
}
int mdcu_set(uint32_t reg, uint8_t sub, const mdcu_value_t *in)
{
    if (!in) { errno = EINVAL; return -1; }
    switch (in->type) {
    case MDCU_T_BIT: return mdcu_set_bit(reg, sub, in->v.b);
    case MDCU_T_U8:  return mdcu_set_u8 (reg, sub, in->v.u8);
    case MDCU_T_I8:  return mdcu_set_i8 (reg, sub, in->v.i8);
    case MDCU_T_U16: return mdcu_set_u16(reg, in->v.u16);
    case MDCU_T_I16: return mdcu_set_i16(reg, in->v.i16);
    case MDCU_T_U32: return mdcu_set_u32(reg, in->v.u32);
    case MDCU_T_I32: return mdcu_set_i32(reg, in->v.i32);
    case MDCU_T_F32: return mdcu_set_f32(reg, in->v.f32);
    case MDCU_T_U64: return mdcu_set_u64(reg, in->v.u64);
    case MDCU_T_I64: return mdcu_set_i64(reg, in->v.i64);
    case MDCU_T_F64: return mdcu_set_f64(reg, in->v.f64);
    default: errno = EINVAL; return -1;
    }
}
