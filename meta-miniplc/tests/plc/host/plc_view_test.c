/* What the touchscreen's PLC page shows: pv_get() with every state of the tags. */
#define _GNU_SOURCE
#include "plc_view.h"

#include <mdcu_pool.h>
#include <mdcu_tag.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); bad++; } else good++; } while (0)
static int good, bad;

static const char *const k_id[] = { "plc.state", "plc.scan_us", "plc.scan_max_us", "plc.late_max_us", "plc.missed", "plc.math_errors",
                                    "io.di1", "io.di2", "io.di3", "io.di4", "io.do1", "io.do2", "io.do3", "io.do4" };
#define N (int)(sizeof(k_id) / sizeof(k_id[0]))

static void publish(uint32_t base)
{
    mdcu_tag_desc_t d[N];
    memset(d, 0, sizeof(d));
    for (int i = 0; i < N; i++) {
        snprintf(d[i].id, sizeof(d[i].id), "%s", k_id[i]);
        snprintf(d[i].source, sizeof(d[i].source), "plc");
        d[i].scale = 1; d[i].count = 1; d[i].stale_ms = 300; d[i].address = base + 2U * (unsigned)i;
        d[i].type = i == 0 ? MDCU_TT_U16 : i < 6 ? MDCU_TT_U32 : MDCU_TT_BOOL;
    }
    if (mdcu_tags_publish(d, N, NULL) != 0) { perror("publish"); exit(2); }
}
static void put(const char *id, uint32_t v)
{
    mdcu_tag_ref_t r;
    mdcu_tag_desc_t d;
    uint16_t w[2] = { (uint16_t)v, (uint16_t)(v >> 16) };
    if (mdcu_tag_find(id, &r) != 0 || mdcu_tag_desc(&r, &d) != 0 || mdcu_tag_write(&r, w, mdcu_tag_words(&d)) != 0) { perror(id); exit(2); }
}
static void put_all(uint32_t state) { for (int i = 1; i < N; i++) put(k_id[i], i < 6 ? (unsigned)i * 100000U : 0); put("plc.state", state); }
static void file(const char *text)
{
    static int n;
    FILE *f = fopen(PLC_APPLIED_FILE ".new", "w");
    fprintf(f, "%s%*s", text, ++n, "");             /* another size each time */
    fclose(f);
    rename(PLC_APPLIED_FILE ".new", PLC_APPLIED_FILE);
}

int main(void)
{
    plc_view_t p;
    pv_get(&p);                                      /* no pool, no file */
    CHECK(!p.alive && !p.io_ok && p.programs == 0);
    shm_unlink(MDCU_SHM_NAME);
    if (mdcu_pool_open() != 0) { perror("pool"); return 2; }
    pv_get(&p);                                      /* no tags: plc-firmware not started */
    CHECK(!p.alive && !p.io_ok);
    publish(1000);
    pv_get(&p);                                      /* never written */
    CHECK(!p.alive && !p.io_ok);

    put_all(0); pv_get(&p); CHECK(p.alive && p.io_ok && p.state == 0 && p.dout == 0);
    put_all(1); put("io.do4", 1); put("io.di2", 1);
    pv_get(&p);
    CHECK(p.alive && p.state == 1 && p.dout == 8 && p.di == 2);
    CHECK(p.scan_us == 100000 && p.scan_max_us == 200000 && p.late_max_us == 300000 && p.missed == 400000 && p.math_errors == 500000);
    put("plc.state", 2); pv_get(&p); CHECK(p.alive && p.state == 2);

    usleep(400000);                                  /* plc-runtime died: never "running" */
    put_all(1); usleep(400000); pv_get(&p);
    CHECK(!p.alive && !p.io_ok);
    for (int i = 0; i < 6; i++) put(k_id[i], 1);     /* alive, but without I/O */
    pv_get(&p); CHECK(p.alive && !p.io_ok);
    put_all(1); publish(2000);                       /* table replaced: addresses moved */
    put_all(1); put("io.do1", 1);
    pv_get(&p); CHECK(p.alive && p.io_ok && p.dout == 1);

    file("{\"version\":6,\"time\":1796055456,\"project\":{\"cycleMs\":10,\"programs\":[{\"name\":\"Off_LD\",\"enabled\":false},"
         "{\"name\":\"Blink_LD\",\"enabled\":true},{\"name\":\"Old_ST\"}]}}");
    pv_get(&p);
    CHECK(p.programs == 2 && !strcmp(p.program, "Blink_LD") && p.cycle_ms == 10 && p.version == 6 && p.applied == 1796055456);
    file("{\"version\":7,\"project\":{\"cycleMs\":20,\"programs\":[]}}"); pv_get(&p);
    CHECK(p.programs == 0 && p.version == 7);
    const char *junk[] = { "", "x", "{", "[]", "5", "null", "{\"project\":5}", "{\"project\":{\"programs\":[5,null,{\"name\":7}]}}",
                           "{\"project\":{\"programs\":{}}}", "{\"project\":null}" };
    for (size_t i = 0; i < sizeof(junk) / sizeof(junk[0]); i++) { file(junk[i]); pv_get(&p); CHECK(p.version == 0); }
    unlink(PLC_APPLIED_FILE); pv_get(&p); CHECK(p.programs == 0 && p.alive);

    shm_unlink(MDCU_SHM_NAME);
    printf("%d ok, %d failed\n", good, bad);
    return bad != 0;
}
