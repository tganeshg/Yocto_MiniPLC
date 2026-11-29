/**
 * @file  mdcu_pool_int.h
 * @brief Shared-memory layout and locking, private to libmdcu-pool.
 */
#ifndef MDCU_POOL_INT_H
#define MDCU_POOL_INT_H

#include "mdcu_pool.h"
#include "mdcu_tag.h"

#include <pthread.h>
#include <stdint.h>

#define MDCU_MAGIC      0x4D444355U   /* 'MDCU' */
#define MDCU_VERSION    0x00030000U   /* major.minor */

/* Lock-free attempts before a reader takes the lock instead of spinning. */
#define MDCU_READ_TRIES 64
/* Longest wait for the lock. A writer holds it for microseconds; only one that
 * is stopped (SIGSTOP, debugger) in the middle of a write gets near this. */
#define MDCU_LOCK_MS    100

/* One tag: descriptor (written only by mdcu_tags_publish) + live status. */
typedef struct {
    mdcu_tag_desc_t d;
    uint64_t        fp;          /* fingerprint of id + memory layout */
    uint64_t        good_ms;     /* CLOCK_MONOTONIC of the last good value */
    uint32_t        errors;
    uint16_t        state;       /* TS_* */
    uint16_t        reason;      /* mdcu_reason_t */
} mdcu_tag_slot_t;

enum { TS_WAITING = 0, TS_GOOD, TS_BAD };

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

    /* Tag table, see mdcu_tag.c. Protected by the same lock and seqlock as the
     * registers, so a value and its quality are read as one snapshot. */
    uint32_t         tag_gen;      /* bumped by every publish; 0 = never */
    uint32_t         tag_n;        /* slots in use */
    mdcu_tag_slot_t  tag[MDCU_TAG_MAX];
} mdcu_shm_t;

#define MDCU_HIDDEN __attribute__((visibility("hidden")))
extern MDCU_HIDDEN mdcu_shm_t *g_shm;          /* NULL until mdcu_pool_open() */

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
MDCU_HIDDEN int  pool_lock(void);              /* 0, or -1 with errno */
MDCU_HIDDEN void pool_unlock(void);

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

#endif /* MDCU_POOL_INT_H */
