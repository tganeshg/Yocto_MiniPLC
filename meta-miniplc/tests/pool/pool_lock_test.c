/*
 * Lock test for libmdcu-pool: several writer processes, writers dying or being
 * stopped in the middle of a write, and processes racing to create the pool.
 *
 * Uses its own segment (MDCU_SHM_NAME on the command line), so it is safe to
 * run on a live device. Includes mdcu_pool.c to reach the internal wr_begin().
 * Build and run with run_pool_test.sh.
 */
#include "mdcu_pool.c"

#include <signal.h>
#include <sys/wait.h>

#ifndef KILLS
#define KILLS 300
#endif

static int fails;
#define CHECK(c, ...) do { printf((c) ? "  PASS  " : "  FAIL  "); if (!(c)) fails++; \
    printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void fresh(void)
{
    mdcu_pool_close();
    (void)shm_unlink(MDCU_SHM_NAME);
    if (mdcu_pool_open() != 0) { perror("mdcu_pool_open"); exit(64); }
}
static void reap(pid_t p) { kill(p, SIGKILL); waitpid(p, NULL, 0); }

/* Endless writer: u32 / u64 / 60-register block, every bit equal. */
static pid_t writer(uint32_t reg, int kind)
{
    pid_t p = fork();
    if (p) return p;
    for (uint64_t v = 0;; v = ~v) {
        if (kind == 0)      (void)mdcu_set_u32(reg, (uint32_t)v);
        else if (kind == 1) (void)mdcu_set_u64(reg, v);
        else {
            uint16_t b[60];
            for (int i = 0; i < 60; i++) b[i] = (uint16_t)v;
            (void)mdcu_write_block(reg, b, 60);
        }
    }
}

static void torn_reads(void)
{
    printf("\n-- three writers (u32, u64, block), one reader, 4 s\n");
    fresh();
    pid_t a = writer(7000, 0), b = writer(8000, 1), c = writer(9000, 2);
    long n = 0, torn = 0, changes = 0;
    uint32_t prev = 1, seq0 = g_shm->seq;
    for (double end = now() + 4; now() < end; )
        for (int k = 0; k < 500; k++, n++) {
            uint32_t v = mdcu_get_u32(7000);
            uint64_t w = mdcu_get_u64(8000);
            uint16_t blk[60];
            if (v != 0 && v != UINT32_MAX) torn++;
            if (w != 0 && w != UINT64_MAX) torn++;
            if (mdcu_read_block(9000, blk, 60) != 0) torn++;
            for (int i = 1; i < 60; i++) if (blk[i] != blk[0]) { torn++; break; }
            if (v != prev) { changes++; prev = v; }
        }
    uint32_t writes = (g_shm->seq - seq0) / 2;
    reap(a); reap(b); reap(c);
    CHECK(writes > 1000 && changes > 2, "writers were active (%u writes, %ld changes seen)",
          writes, changes);
    CHECK(torn == 0, "%ld x3 reads, %ld torn", n, torn);
}

static void died_mid_write(void)
{
    printf("\n-- writer dies exactly between begin and end\n");
    fresh();
    (void)mdcu_set_u32(7000, 42);
    pid_t p = fork();
    if (!p) { (void)wr_begin(); kill(getpid(), SIGKILL); }
    waitpid(p, NULL, 0);
    CHECK(g_shm->seq & 1U, "counter was left busy (precondition)");
    double t = now();
    uint32_t v = mdcu_get_u32(7000);
    CHECK(v == 42 && now() - t < 0.05, "reader still works (%u, %.1f ms)", v, (now() - t) * 1e3);
    CHECK(!(g_shm->seq & 1U), "counter was repaired");
    CHECK(mdcu_set_u32(7000, 43) == 0 && mdcu_get_u32(7000) == 43, "writer still works");

    p = fork();
    if (!p) { (void)wr_begin(); kill(getpid(), SIGKILL); }
    waitpid(p, NULL, 0);
    CHECK(mdcu_set_u32(7000, 44) == 0 && mdcu_get_u32(7000) == 44, "a writer can repair it too");

    p = fork();
    if (!p) { (void)pool_lock(); kill(getpid(), SIGKILL); }    /* a reader's fallback */
    waitpid(p, NULL, 0);
    CHECK(mdcu_set_u32(7000, 45) == 0, "reader dying with the lock is repaired");
}

static void random_kills(void)
{
    printf("\n-- %d random kills of a busy writer, another writer running\n", KILLS);
    fresh();
    pid_t other = writer(9000, 2);
    int hung = 0, bad = 0;
    for (int i = 0; i < KILLS; i++) {
        pid_t w = writer(8000, 1);
        usleep((useconds_t)(1000 + rand() % 4000));
        kill(w, SIGKILL); waitpid(w, NULL, 0);
        pid_t r = fork();
        if (!r) {
            alarm(2);
            if (mdcu_set_u32(7000, (uint32_t)i) != 0 || mdcu_get_u32(7000) != (uint32_t)i) _exit(1);
            _exit(0);
        }
        int st; waitpid(r, &st, 0);
        if (WIFSIGNALED(st)) hung++;
        else if (WEXITSTATUS(st)) bad++;
    }
    reap(other);
    CHECK(hung == 0 && bad == 0, "%d hung, %d wrong", hung, bad);
}

static void stopped_mid_write(void)
{
    printf("\n-- writer frozen (SIGSTOP) in the middle of a write\n");
    fresh();
    (void)mdcu_set_u32(7000, 5);
    pid_t p = fork();
    if (!p) { (void)wr_begin(); raise(SIGSTOP); wr_end(); _exit(0); }
    waitpid(p, NULL, WUNTRACED);
    uint16_t b[2];
    double t = now(); errno = 0;
    int rc = mdcu_read_block(7000, b, 2); int e = errno;
    double dt = now() - t;
    CHECK(rc == -1 && e == ETIMEDOUT && dt < 0.5, "block read gives up (%s, %.0f ms)", strerror(e), dt * 1e3);
    t = now(); errno = 0;
    rc = mdcu_set_u32(7000, 6); e = errno; dt = now() - t;
    CHECK(rc == -1 && e == ETIMEDOUT && dt < 0.5, "write gives up (%s, %.0f ms)", strerror(e), dt * 1e3);
    CHECK(mdcu_set_u16(7100, 9) == 0 && mdcu_get_u16(7100) == 9, "16-bit access is unaffected");
    kill(p, SIGCONT); waitpid(p, NULL, 0);
    CHECK(mdcu_set_u32(7000, 7) == 0 && mdcu_get_u32(7000) == 7, "recovers once it continues");
}

static void create_race(void)
{
    printf("\n-- 8 processes create the pool at once, 100 rounds\n");
    int lost = 0, err = 0;
    for (int round = 0; round < 100; round++) {
        mdcu_pool_close();
        (void)shm_unlink(MDCU_SHM_NAME);
        pid_t k[8];
        int go[2];
        if (pipe(go)) exit(64);
        for (int i = 0; i < 8; i++)
            if (!(k[i] = fork())) {
                char c; close(go[1]); (void)!read(go[0], &c, 1);
                if (mdcu_pool_open() != 0) _exit(1);
                _exit(mdcu_set_u32(7000u + 2u * (uint32_t)i, 100u + (uint32_t)i) != 0);
            }
        close(go[0]); close(go[1]);
        for (int i = 0; i < 8; i++) { int st; waitpid(k[i], &st, 0); if (st) err++; }
        if (mdcu_pool_open() != 0) { err++; continue; }
        for (uint32_t i = 0; i < 8; i++) if (mdcu_get_u32(7000 + 2 * i) != 100 + i) lost++;
    }
    CHECK(err == 0 && lost == 0, "%d errors, %d values wiped", err, lost);
}

static void half_created(void)
{
    printf("\n-- unusual segments\n");
    fresh();
    (void)mdcu_set_u32(7000, 5);
    g_shm->magic = 0;                       /* creator died before finishing */
    mdcu_pool_close();
    CHECK(mdcu_pool_open() == 0 && mdcu_set_u32(7000, 6) == 0, "half-created pool is redone");
    g_shm->version = 0x00990000U;           /* someone else's layout */
    mdcu_pool_close();
    errno = 0;
    CHECK(mdcu_pool_open() == -1 && errno == EPROTO, "other layout is refused, not wiped");
}

int main(void)
{
    printf("== libmdcu-pool lock test on %s\n", MDCU_SHM_NAME);
    died_mid_write();
    stopped_mid_write();
    half_created();
    create_race();
    random_kills();
    torn_reads();
    mdcu_pool_close();
    (void)shm_unlink(MDCU_SHM_NAME);
    printf("\n%s\n", fails ? "FAILED" : "ALL PASS");
    return fails ? 1 : 0;
}
