/*
 * Tag table test (mdcu_tag.c): validation, types, quality and age, republishing,
 * and behaviour when writers or the publisher are killed.
 * Own segment, safe on a live device. Build and run with run_pool_test.sh.
 */
#include "mdcu_pool.c"
#include "mdcu_tag.c"

#include <signal.h>
#include <sys/wait.h>

#ifndef KILLS
#define KILLS 300
#endif

static int fails;
#define CHECK(c, ...) do { int ok_ = (c); fails += !ok_; printf(ok_ ? "  PASS  " : "  FAIL  "); \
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
static mdcu_tag_desc_t mk(const char *id, mdcu_tag_type_t t, uint32_t addr, uint16_t count)
{
    mdcu_tag_desc_t d;
    memset(&d, 0, sizeof(d));
    snprintf(d.id, sizeof(d.id), "%s", id);
    snprintf(d.source, sizeof(d.source), "test");
    d.type = (uint8_t)t; d.address = addr; d.count = count;
    d.scale = 1.0; d.stale_ms = 10000;
    return d;
}
static mdcu_tag_ref_t ref(const char *id)
{
    mdcu_tag_ref_t r = {0};
    if (mdcu_tag_find(id, &r) != 0) printf("  (no tag %s: %s)\n", id, strerror(errno));
    return r;
}
static mdcu_tag_val_t rd(const char *id, uint16_t i)
{
    mdcu_tag_val_t v;
    mdcu_tag_ref_t r = ref(id);
    memset(&v, 0, sizeof(v));
    if (mdcu_tag_read(&r, i, &v) != 0) { v.quality = (mdcu_quality_t)99; }
    return v;
}
static int wr(const char *id, uint64_t u, uint32_t n)
{
    uint16_t w[4] = { (uint16_t)u, (uint16_t)(u >> 16), (uint16_t)(u >> 32), (uint16_t)(u >> 48) };
    mdcu_tag_ref_t r = ref(id);
    return mdcu_tag_write(&r, w, n);
}
#define PUB(a, n) mdcu_tags_publish((a), (n), NULL)

static void validation(void)
{
    printf("\n-- what can be published\n");
    mdcu_tag_desc_t g = mk("meter1.e_imp", MDCU_TT_U32, 6100, 1), d;
    uint32_t bad = 99;
    mdcu_tag_ref_t r;

    mdcu_pool_close();
    CHECK(PUB(&g, 1) == -1 && errno == ENODEV, "pool not open: refused");
    fresh();
    CHECK(mdcu_tag_generation() == 0 && mdcu_tag_count() == 0 &&
          mdcu_tag_find("x", &r) == -1 && errno == ENOENT, "no table yet: nothing found");
    CHECK(PUB(&g, 1) == 0 && mdcu_tag_generation() == 1 && mdcu_tag_count() == 1, "valid tag accepted");

    const char *ids[] = { "", "Meter.x", "a b", "a-b", ".a", "a.", "a..b", "a/b", "caf\xc3\xa9" };
    int rej = 0;
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        d = mk(ids[i], MDCU_TT_U16, 6100, 1);
        rej += PUB(&d, 1) == -1 && errno == EINVAL;
    }
    CHECK(rej == (int)(sizeof(ids) / sizeof(ids[0])), "bad ids refused (%d)", rej);
    memset(d.id, 'a', sizeof(d.id));
    CHECK(PUB(&d, 1) == -1 && errno == EINVAL, "unterminated id refused");

    struct { const char *what; mdcu_tag_desc_t d; } c[12];
    int n = 0;
#define BAD(text, stmt) do { c[n].what = text; c[n].d = g; { mdcu_tag_desc_t *p = &c[n].d; stmt; } n++; } while (0)
    BAD("unknown type",          p->type = 50);
    BAD("count 0",               p->count = 0);
    BAD("stale 0",               p->stale_ms = 0);
    BAD("scale 0",               p->scale = 0);
    BAD("scale NaN",             p->scale = NAN);
    BAD("offset infinite",       p->offset = INFINITY);
    BAD("past the pool end",     p->address = 49999);
    BAD("array past the end",    p->address = 49000; p->count = 501);
    BAD("no source",             p->source[0] = 0);
    BAD("string without length", p->type = MDCU_TT_STR);
    BAD("string array",          p->type = MDCU_TT_STR; p->str_words = 4; p->count = 2);
    BAD("string too long",       p->type = MDCU_TT_STR; p->str_words = 126);
    rej = 0;
    for (int i = 0; i < n; i++) {
        int ok = PUB(&c[i].d, 1) == -1 && errno == EINVAL;
        if (!ok) printf("  accepted: %s\n", c[i].what);
        rej += ok;
    }
    CHECK(rej == n, "bad fields refused (%d)", rej);

    mdcu_tag_desc_t two[2] = { g, g };
    CHECK(mdcu_tags_publish(two, 2, &bad) == -1 && errno == EEXIST && bad == 1, "repeated id refused, entry 1 named");
    static mdcu_tag_desc_t many[MDCU_TAG_MAX + 1];
    for (uint32_t i = 0; i <= MDCU_TAG_MAX; i++) {
        char id[32]; snprintf(id, sizeof(id), "t.n%u", i);
        many[i] = mk(id, MDCU_TT_U32, 6000 + 2 * i, 1);
    }
    CHECK(PUB(many, MDCU_TAG_MAX + 1) == -1 && errno == E2BIG, "513 tags refused");
    CHECK(mdcu_tag_generation() == 1 && mdcu_tag_count() == 1 && mdcu_tag_find("meter1.e_imp", &r) == 0,
          "refused tables changed nothing");
    double t0 = now();
    CHECK(PUB(many, MDCU_TAG_MAX) == 0 && mdcu_tag_count() == 512, "512 tags accepted (%.1f ms)", (now() - t0) * 1e3);
    t0 = now();
    int same = PUB(many, MDCU_TAG_MAX);
    CHECK(same == 0, "republish unchanged (%.1f ms)", (now() - t0) * 1e3);
    t0 = now();
    for (int i = 0; i < 1000; i++) (void)mdcu_tag_find("t.n511", &r);
    double tf = (now() - t0) * 1e3;
    mdcu_tag_val_t v;
    t0 = now();
    for (int i = 0; i < 1000; i++) (void)mdcu_tag_read(&r, 0, &v);
    printf("        find last of 512: %.1f us, read: %.1f us\n", tf, (now() - t0) * 1e3);
    CHECK(PUB(NULL, 0) == 0 && mdcu_tag_count() == 0 && mdcu_tag_find("t.n1", &r) == -1, "empty table is allowed");
}

static void types(void)
{
    printf("\n-- types, low word first, scaling\n");
    fresh();
    mdcu_tag_desc_t t[] = {
        mk("t.b", MDCU_TT_BOOL, 6000, 1), mk("t.u16", MDCU_TT_U16, 6010, 1), mk("t.i16", MDCU_TT_I16, 6020, 1),
        mk("t.u32", MDCU_TT_U32, 6030, 1), mk("t.i32", MDCU_TT_I32, 6040, 1), mk("t.u64", MDCU_TT_U64, 6050, 1),
        mk("t.i64", MDCU_TT_I64, 6060, 1), mk("t.f32", MDCU_TT_F32, 6070, 1), mk("t.f64", MDCU_TT_F64, 6080, 1),
        mk("t.s", MDCU_TT_STR, 6090, 1), mk("t.arr", MDCU_TT_I32, 6100, 3), mk("t.bits", MDCU_TT_BOOL, 6200, 2000),
    };
    t[9].str_words = 3;
    t[3].scale = 0.001; t[3].offset = -5; t[3].address = 6030;
    CHECK(PUB(t, sizeof(t) / sizeof(t[0])) == 0, "published");

    CHECK(wr("t.b", 1, 1) == 0 && rd("t.b", 0).raw.u == 1, "bool");
    CHECK(wr("t.u16", 65535, 1) == 0 && rd("t.u16", 0).value == 65535, "u16");
    CHECK(wr("t.i16", (uint16_t)-5, 1) == 0 && rd("t.i16", 0).raw.i == -5 && rd("t.i16", 0).value == -5, "i16 negative");
    CHECK(wr("t.u32", 1234567, 2) == 0 && rd("t.u32", 0).raw.u == 1234567 &&
          fabs(rd("t.u32", 0).value - 1229.567) < 1e-9, "u32 scaled: %.3f", rd("t.u32", 0).value);
    CHECK(mdcu_get_u16(6030) == (1234567 & 0xFFFF) && mdcu_get_u32(6030) == 1234567, "pool holds it low word first");
    CHECK(wr("t.i32", (uint32_t)-70000, 2) == 0 && rd("t.i32", 0).raw.i == -70000, "i32 negative");
    CHECK(wr("t.u64", UINT64_MAX, 4) == 0 && rd("t.u64", 0).raw.u == UINT64_MAX, "u64 max exact");
    CHECK(wr("t.i64", (uint64_t)INT64_MIN, 4) == 0 && rd("t.i64", 0).raw.i == INT64_MIN, "i64 min exact");
    float f = -2.5f; uint32_t fb; memcpy(&fb, &f, 4);
    CHECK(wr("t.f32", fb, 2) == 0 && rd("t.f32", 0).value == -2.5, "f32");
    double g = 1e200; uint64_t gb; memcpy(&gb, &g, 8);
    CHECK(wr("t.f64", gb, 4) == 0 && rd("t.f64", 0).value == 1e200, "f64");
    CHECK(wr("t.s", 0x65746D /* "mte" */ | ((uint64_t)'r' << 24) | ((uint64_t)'!' << 32), 3) == 0 &&
          !strcmp(rd("t.s", 0).str, "mter!"), "string \"%s\"", rd("t.s", 0).str);
    CHECK(wr("t.s", 0x6161616161616161ULL, 3) == 0 && !strcmp(rd("t.s", 0).str, "aaaaaa"), "string filling its space");

    uint16_t a[6] = { 1, 0, 2, 0, 0xFFFF, 0xFFFF };
    mdcu_tag_ref_t r = ref("t.arr");
    CHECK(mdcu_tag_write(&r, a, 6) == 0 && rd("t.arr", 0).raw.i == 1 && rd("t.arr", 1).raw.i == 2 &&
          rd("t.arr", 2).raw.i == -1, "array elements");
    mdcu_tag_val_t v;
    CHECK(mdcu_tag_read(&r, 3, &v) == -1 && errno == ERANGE, "index past the array refused");
    CHECK(mdcu_tag_write(&r, a, 2) == -1 && errno == EINVAL, "partial write refused");
    static uint16_t bits[2000]; bits[1999] = 1;
    r = ref("t.bits");
    CHECK(mdcu_tag_write(&r, bits, 2000) == 0 && rd("t.bits", 1999).raw.u == 1 && rd("t.bits", 1998).raw.u == 0,
          "2000-bit array");
}

static void quality(void)
{
    printf("\n-- quality and age\n");
    fresh();
    mdcu_tag_desc_t t[] = { mk("m.v", MDCU_TT_U32, 6000, 1), mk("m.f", MDCU_TT_F32, 6010, 1) };
    t[0].stale_ms = 200;
    (void)PUB(t, 2);
    mdcu_tag_val_t v = rd("m.v", 0);
    CHECK(v.quality == MDCU_Q_WAITING && v.age_ms == MDCU_TAG_NEVER, "never read: waiting");
    (void)wr("m.v", 77, 2); v = rd("m.v", 0);
    CHECK(v.quality == MDCU_Q_GOOD && v.raw.u == 77 && v.age_ms < 100, "read: good, age %u ms", v.age_ms);
    usleep(300000); v = rd("m.v", 0);
    CHECK(v.quality == MDCU_Q_STALE && v.raw.u == 77 && v.age_ms >= 290 && v.age_ms < 800, "nothing new: stale, age %u ms", v.age_ms);
    (void)wr("m.v", 78, 2);
    CHECK(rd("m.v", 0).quality == MDCU_Q_GOOD, "new value: good again");
    mdcu_tag_ref_t r = ref("m.v");
    (void)mdcu_tag_fail(&r, MDCU_R_REJECTED); v = rd("m.v", 0);
    CHECK(v.quality == MDCU_Q_BAD && v.reason == MDCU_R_REJECTED && v.raw.u == 78 && v.errors == 1 && v.age_ms < 100,
          "failed read: bad/%s, last value and its age kept", mdcu_reason_name(v.reason));
    usleep(250000);
    CHECK(rd("m.v", 0).quality == MDCU_Q_BAD, "stays bad, not stale");
    CHECK(mdcu_tag_fail(&r, MDCU_R_NONE) == -1 && errno == EINVAL, "a failure needs a reason");
    (void)wr("m.v", 79, 2); v = rd("m.v", 0);
    CHECK(v.quality == MDCU_Q_GOOD && v.reason == MDCU_R_NONE && v.errors == 1, "recovers, error count kept");
    float f = NAN; uint32_t b; memcpy(&b, &f, 4);
    (void)wr("m.f", b, 2); v = rd("m.f", 0);
    CHECK(v.quality == MDCU_Q_BAD && v.reason == MDCU_R_OUT_OF_RANGE && v.value == 0, "not-a-number is bad, not good");
    CHECK(mdcu_quality_code(MDCU_Q_GOOD) == 192 && mdcu_quality_code(MDCU_Q_STALE) == 500 &&
          mdcu_quality_code(MDCU_Q_BAD) == 0, "codes 192 / 500 / 0");
}

static void republish(void)
{
    printf("\n-- republishing while handles are in use\n");
    fresh();
    mdcu_tag_desc_t t[] = { mk("m.a", MDCU_TT_U32, 6000, 1), mk("m.b", MDCU_TT_U32, 6010, 1), mk("m.c", MDCU_TT_U32, 6020, 1) };
    (void)PUB(t, 3);
    (void)wr("m.a", 1, 2); (void)wr("m.b", 2, 2); (void)wr("m.c", 3, 2);
    mdcu_tag_ref_t ra = ref("m.a"), rb = ref("m.b"), rc = ref("m.c");
    mdcu_tag_val_t v;
    uint32_t g = mdcu_tag_generation();

    snprintf(t[1].unit, sizeof(t[1].unit), "kWh"); t[1].scale = 10;
    (void)PUB(t, 3);
    CHECK(mdcu_tag_generation() != g, "generation changed");
    CHECK(mdcu_tag_read(&rb, 0, &v) == 0 && v.value == 20 && v.quality == MDCU_Q_GOOD, "unit/scale edit: handle and status kept");

    mdcu_tag_desc_t t2[] = { t[2], t[1] };         /* a removed, c and b swapped */
    (void)PUB(t2, 2);
    v = rd("m.c", 0);
    CHECK(v.raw.u == 3 && v.quality == MDCU_Q_GOOD && rd("m.b", 0).quality == MDCU_Q_GOOD, "moved tags keep their status");
    uint16_t w[2] = { 9, 9 };
    CHECK(mdcu_tag_write(&rc, w, 2) == -1 && errno == ESTALE, "old handle of a moved tag: write refused");
    CHECK(mdcu_tag_read(&ra, 0, &v) == -1 && errno == ESTALE, "removed tag: read refused");
    CHECK(mdcu_tag_fail(&ra, MDCU_R_REJECTED) == -1 && errno == ESTALE, "removed tag: fail refused");
    CHECK(mdcu_get_u32(6000) == 1 && mdcu_get_u32(6010) == 2 && mdcu_get_u32(6020) == 3, "no value was overwritten");

    rb = ref("m.b");
    t2[1].address = 6100;
    (void)PUB(t2, 2);
    CHECK(mdcu_tag_write(&rb, w, 2) == -1 && errno == ESTALE && mdcu_get_u32(6010) == 2, "address changed: late write refused");
    CHECK(rd("m.b", 0).quality == MDCU_Q_WAITING, "and the tag starts as waiting");
    rb = ref("m.b");
    t2[1].origin = mdcu_tag_origin("meter %d", 1);
    (void)PUB(t2, 2);
    CHECK(mdcu_tag_write(&rb, w, 2) == -1 && errno == ESTALE, "origin changed: late write refused");
    CHECK(mdcu_tag_origin("meter %d", 1) == t2[1].origin && mdcu_tag_origin("meter %d", 2) != t2[1].origin, "origin is repeatable");
    mdcu_tag_desc_t same[3] = { t2[1], t2[1], t2[1] };
    snprintf(same[1].id, sizeof(same[1].id), "m.b2");
    snprintf(same[2].id, sizeof(same[2].id), "m.b3"); same[2].type = MDCU_TT_I32;
    (void)PUB(same, 3);
    mdcu_tag_ref_t m1, m2;
    CHECK(mdcu_tag_match("test", t2[1].origin, 6100, MDCU_TT_U32, 0, &m1) == 0 && m1.slot == 0 &&
          mdcu_tag_match("test", t2[1].origin, 6100, MDCU_TT_U32, 1, &m2) == 0 && m2.slot == 1 &&
          mdcu_tag_match("test", t2[1].origin, 6100, MDCU_TT_U32, 2, &m2) == -1 && errno == ENOENT, "match finds twins in order");
    CHECK(mdcu_tag_match("dlms", t2[1].origin, 6100, MDCU_TT_U32, 0, &m2) == -1 &&
          mdcu_tag_match("test", 5, 6100, MDCU_TT_U32, 0, &m2) == -1 &&
          mdcu_tag_match("test", t2[1].origin, 6101, MDCU_TT_U32, 0, &m2) == -1, "match needs source, origin and address");
    mdcu_tag_ref_t zero = {0};
    CHECK(mdcu_tag_read(&zero, 0, &v) == -1 && errno == ESTALE, "empty handle refused");
}

static void dead_writers(void)
{
    printf("\n-- writers that die\n");
    fresh();
    mdcu_tag_desc_t t = mk("m.v", MDCU_TT_U64, 6000, 1);
    t.stale_ms = 300;
    (void)PUB(&t, 1);
    pid_t p = fork();
    if (!p) for (uint64_t i = 1;; i++) { (void)wr("m.v", i, 4); usleep(20000); }
    usleep(200000);
    CHECK(rd("m.v", 0).quality == MDCU_Q_GOOD, "running writer: good");
    kill(p, SIGSTOP); usleep(500000);
    CHECK(rd("m.v", 0).quality == MDCU_Q_STALE, "hung writer: stale, with nobody marking it");
    kill(p, SIGCONT); usleep(200000);
    CHECK(rd("m.v", 0).quality == MDCU_Q_GOOD, "continues: good");
    kill(p, SIGKILL); waitpid(p, NULL, 0); usleep(500000);
    mdcu_quality_t q = rd("m.v", 0).quality;
    CHECK(q == MDCU_Q_STALE || q == MDCU_Q_BAD, "killed writer: %s", mdcu_quality_name(q));

    /* die exactly half way through a value */
    (void)wr("m.v", 0x1111222233334444ULL, 4);
    p = fork();
    if (!p) {
        mdcu_tag_ref_t r = ref("m.v");
        (void)wr_begin();
        mdcu_tag_slot_t *s = &g_shm->tag[r.slot];
        s->state = TS_BAD; s->reason = MDCU_R_INTERRUPTED; s->good_ms = 0;    /* as mdcu_tag_write() */
        g_shm->regs[6000] = 0xDEAD;
        kill(getpid(), SIGKILL);
    }
    waitpid(p, NULL, 0);
    mdcu_tag_val_t v = rd("m.v", 0);
    CHECK(v.quality == MDCU_Q_BAD && v.reason == MDCU_R_INTERRUPTED && v.age_ms == MDCU_TAG_NEVER, "half-written value is bad");
    mdcu_tag_ref_t r = ref("m.v");
    (void)mdcu_tag_fail(&r, MDCU_R_NO_CONNECTION);
    CHECK(rd("m.v", 0).age_ms == MDCU_TAG_NEVER, "and is not offered as a last good value later");
}

/* Values are 0xKKKKKKKKKKKKKKKK patterns with K fixed per tag, so any mix-up of
 * tags or any torn value is visible. */
static void chaos(void)
{
    printf("\n-- %d rounds: 2 drivers, publisher and readers, random kills\n", KILLS);
    fresh();
    mdcu_tag_desc_t A[] = { mk("m.a", MDCU_TT_U64, 6000, 1), mk("m.b", MDCU_TT_U64, 6010, 1), mk("m.c", MDCU_TT_U16, 6020, 1) };
    mdcu_tag_desc_t B[] = { mk("m.b", MDCU_TT_U64, 6110, 1), mk("m.x", MDCU_TT_U16, 6200, 1), mk("m.a", MDCU_TT_U64, 6100, 1) };
    for (int i = 0; i < 3; i++) A[i].stale_ms = B[i].stale_ms = 60000;
    (void)PUB(A, 3);
    long reads = 0, good = 0, wrong = 0, half = 0, hung = 0, gens = 0;
    for (int round = 0; round < KILLS; round++) {
        pid_t w[2], pub;
        for (int k = 0; k < 2; k++)
            if (!(w[k] = fork())) {
                const char *id = k ? "m.b" : "m.a";
                uint64_t pat = k ? 0xBBBBBBBBBBBBBBBBULL : 0xAAAAAAAAAAAAAAAAULL;
                mdcu_tag_ref_t r;
                for (;;) if (mdcu_tag_find(id, &r) == 0)
                    for (int i = 0; i < 20; i++) {
                        uint16_t v[4] = { (uint16_t)pat, (uint16_t)pat, (uint16_t)pat, (uint16_t)pat };
                        if (mdcu_tag_write(&r, v, 4) != 0) break;
                        if (i == 10) (void)mdcu_tag_fail(&r, MDCU_R_REJECTED);
                    }
            }
        if (!(pub = fork())) for (int i = 0;; i++) { (void)PUB(i & 1 ? A : B, 3); usleep(200); }
        uint32_t g0 = mdcu_tag_generation();
        for (double end = now() + 0.005 + (rand() % 10) / 1000.0; now() < end; reads++) {
            mdcu_tag_ref_t r; mdcu_tag_val_t v;
            int b = (int)(reads & 1);
            if (mdcu_tag_find(b ? "m.b" : "m.a", &r) != 0) continue;
            if (mdcu_tag_read(&r, 0, &v) != 0) { if (errno == ETIMEDOUT) hung++; continue; }
            if (v.quality == MDCU_Q_GOOD) {
                good++;
                if (v.raw.u != (b ? 0xBBBBBBBBBBBBBBBBULL : 0xAAAAAAAAAAAAAAAAULL)) wrong++;
            }
        }
        gens += (long)(mdcu_tag_generation() - g0);
        pid_t all[3] = { w[0], w[1], pub };
        for (int i = 0; i < 3; i++) { kill(all[i], SIGKILL); waitpid(all[i], NULL, 0); }
        /* a dead publisher leaves a whole table or none */
        uint32_t n = mdcu_tag_count();
        mdcu_tag_ref_t r; mdcu_tag_desc_t d;
        if (n == 3) {
            int isA = mdcu_tag_find("m.c", &r) == 0, isB = mdcu_tag_find("m.x", &r) == 0;
            if (isA == isB) half++;
            for (uint32_t i = 0; i < 3; i++)
                if (mdcu_tag_at(i, &r) || mdcu_tag_desc(&r, &d) || fingerprint(&d) != r.fp) half++;
        } else if (n != 0) half++;
        if (PUB(A, 3) != 0) hung++;
    }
    CHECK(good > 100 && gens > KILLS, "activity: %ld reads (%ld good), %ld publishes", reads, good, gens);
    CHECK(wrong == 0, "%ld good values torn or from another tag", wrong);
    CHECK(half == 0, "%ld half tables after a publisher was killed", half);
    CHECK(hung == 0, "%ld hangs", hung);
}

static void killed_in_write(void)
{
    printf("\n-- %d kills of a driver writing a 2000-register tag\n", KILLS);
    fresh();
    mdcu_tag_desc_t t = mk("m.big", MDCU_TT_BOOL, 6000, 2000);
    (void)PUB(&t, 1);
    mdcu_tag_ref_t r = ref("m.big");
    int hits = 0, lied = 0;
    for (int k = 0; k < KILLS; k++) {
        pid_t p = fork();
        if (!p) {
            static uint16_t w[2000];
            for (uint16_t v = 1;; v = (uint16_t)!v) {
                for (int i = 0; i < 2000; i++) w[i] = v;
                (void)mdcu_tag_write(&r, w, 2000);
            }
        }
        usleep((useconds_t)(1000 + rand() % 3000));
        kill(p, SIGKILL); waitpid(p, NULL, 0);
        uint16_t w[2000]; mdcu_tag_val_t v;
        int mixed = 0;
        (void)mdcu_read_block(6000, w, 2000);
        for (int i = 1; i < 2000; i++) mixed |= w[i] != w[0];
        if (mdcu_tag_read(&r, 0, &v) != 0) lied++;
        hits += mixed;
        if (mixed && (v.quality == MDCU_Q_GOOD || v.age_ms != MDCU_TAG_NEVER)) lied++;
    }
    CHECK(lied == 0, "half-written %d times, shown as good %d times", hits, lied);
}

static void killed_in_publish(void)
{
    printf("\n-- %d kills of a publisher replacing 512 tags\n", KILLS);
    fresh();
    static mdcu_tag_desc_t A[MDCU_TAG_MAX], B[MDCU_TAG_MAX];
    for (uint32_t i = 0; i < MDCU_TAG_MAX; i++) {
        char id[32]; snprintf(id, sizeof(id), "t.n%u", i);
        A[i] = B[i] = mk(id, MDCU_TT_U16, 6000 + i, 1);
        A[i].label[0] = 'A'; B[i].label[0] = 'B';
    }
    int empty = 0, mixed = 0;
    for (int k = 0; k < KILLS; k++) {
        (void)PUB(A, MDCU_TAG_MAX);
        pid_t p = fork();
        if (!p) for (int i = 0;; i++) (void)PUB(i & 1 ? A : B, MDCU_TAG_MAX);
        usleep((useconds_t)(1000 + rand() % 3000));
        kill(p, SIGKILL); waitpid(p, NULL, 0);
        uint32_t n = mdcu_tag_count();
        if (n == 0) { empty++; continue; }
        char first = 0;
        for (uint32_t i = 0; i < n; i++) {
            mdcu_tag_ref_t r; mdcu_tag_desc_t d;
            if (mdcu_tag_at(i, &r) || mdcu_tag_desc(&r, &d)) { mixed++; break; }
            if (!first) first = d.label[0];
            if (d.label[0] != first) { mixed++; break; }
        }
    }
    CHECK(mixed == 0, "%d times empty (killed midway), %d times half old and half new", empty, mixed);
    CHECK(PUB(A, MDCU_TAG_MAX) == 0 && mdcu_tag_count() == MDCU_TAG_MAX, "the next publisher restores it");
}

int main(void)
{
    printf("== libmdcu-pool tag test on %s (table %zu KB)\n", MDCU_SHM_NAME,
           (sizeof(mdcu_shm_t) - sizeof(((mdcu_shm_t *)0)->regs)) / 1024);
    validation();
    types();
    quality();
    republish();
    dead_writers();
    killed_in_write();
    killed_in_publish();
    chaos();
    mdcu_pool_close();
    (void)shm_unlink(MDCU_SHM_NAME);
    printf("\n%s\n", fails ? "FAILED" : "ALL PASS");
    return fails ? 1 : 0;
}
