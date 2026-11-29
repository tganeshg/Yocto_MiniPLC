/*
 * Native host test for the HMI's DLMS master (dlms_master.c + the Gurux
 * bridge) against tests/dlms/dlms_sim.py.  No Pi, no LVGL, no json-c: the
 * poller is driven through dlc_set_config() and the result is checked by
 * reading the register pool back.
 *
 *   dlms_host_test <ip> <port> <client> <none|low> [password]
 *
 * Exit codes: 0 = values mirrored correctly, 1 = wrong/missing values,
 *             2 = could not connect / associate (expected for the
 *                 wrong-password and closed-port scenarios).
 *
 * Expected values and pool addresses must match tests/dlms/dlms_seed.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <mdcu_pool.h>
#include <mdcu_regmap.h>
#include "dlms_master.h"

/* The poller's dlc_load_config() calls dlc_config_load() (in dlms_config.c,
 * which needs json-c). This native test drives the poller via dlc_set_config()
 * and never loads JSON, so stub the parser rather than require json-c on the
 * build host. */
int dlc_config_load(const char *p, dlc_conn_t *c, dlc_read_t *r, int m, int *n)
{
    (void)p; (void)c; (void)r; (void)m;
    if (n) *n = 0;
    return 0;
}

int dlc_dtype_words(dlc_dtype_t dt)
{
    return dt <= DLC_DT_I16 ? 1 : (dt == DLC_DT_U32 || dt == DLC_DT_I32 || dt == DLC_DT_F32) ? 2 : 4;
}

#define POOL_BASE 6100

static int fails;
#define CHECK(cond, ...) do { \
    if (cond) printf("  PASS  "); else { printf("  FAIL  "); fails++; } \
    printf(__VA_ARGS__); printf("\n"); } while (0)

static dlc_read_t mk(const char *name, const char *obis, dlc_dtype_t dt, uint16_t addr)
{
    dlc_read_t r;
    memset(&r, 0, sizeof(r));
    snprintf(r.name, sizeof(r.name), "%s", name);
    snprintf(r.obis, sizeof(r.obis), "%s", obis);
    r.enabled = true; r.obj_type = DLC_OBJ_REGISTER; r.attribute = 2;
    r.dtype = dt; r.multiplier = 1.0; r.pool_address = addr;
    return r;
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: %s ip port client none|low [password]\n", argv[0]);
        return 64;
    }
    if (mdcu_pool_open() != 0) { perror("mdcu_pool_open"); return 64; }

    dlc_conn_t c;
    memset(&c, 0, sizeof(c));
    snprintf(c.ip_address, sizeof(c.ip_address), "%s", argv[1]);
    c.port = (uint16_t)atoi(argv[2]);
    c.client_address = (uint16_t)atoi(argv[3]);
    c.server_address = 1;
    c.low_auth = !strcmp(argv[4], "low");
    if (argc > 5) snprintf(c.password, sizeof(c.password), "%s", argv[5]);
    c.poll_ms = 100;
    c.enabled = true;

    dlc_read_t r[5] = {
        mk("E_IMP", "1.0.1.8.0.255",  DLC_DT_U32, POOL_BASE + 0),
        mk("P_IMP", "1.0.1.7.0.255",  DLC_DT_U32, POOL_BASE + 2),
        mk("U_L1",  "1.0.32.7.0.255", DLC_DT_U16, POOL_BASE + 4),
        mk("I_L1",  "1.0.31.7.0.255", DLC_DT_U16, POOL_BASE + 5),
        mk("FREQ",  "1.0.14.7.0.255", DLC_DT_U16, POOL_BASE + 6),
    };
    for (int i = 0; i < 5; i++) mdcu_set_u16(POOL_BASE + i, 0);   /* start clean */
    mdcu_set_u16(POOL_BASE + 6, 0);
    dlc_set_config(&c, r, 5);

    /* Poll until the first good cycle (or give up). */
    dlc_data_t d;
    for (int t = 0; t < 30; t++) {
        dlc_poll_all();
        dlc_get_data(&d);
        if (d.success_count >= 5) break;
        usleep(150 * 1000);
    }
    dlc_get_data(&d);
    if (!dlc_is_connected()) {
        printf("  not connected (errors=%u)\n", d.error_count);
        dlc_deinit();
        return 2;
    }

    CHECK(dlc_is_connected(), "connected, %u good reads", d.success_count);
    CHECK(!strcmp(d.meter_id, "FLEXIDON-SIM-0001"), "meter id \"%s\"", d.meter_id);
    CHECK(mdcu_get_u32(POOL_BASE + 0) == 1234567, "E_IMP pool = %u", mdcu_get_u32(POOL_BASE + 0));
    CHECK(mdcu_get_u32(POOL_BASE + 2) == 1500,    "P_IMP pool = %u", mdcu_get_u32(POOL_BASE + 2));
    CHECK(mdcu_get_u16(POOL_BASE + 4) == 2301,    "U_L1  pool = %u", mdcu_get_u16(POOL_BASE + 4));
    CHECK(mdcu_get_u16(POOL_BASE + 5) == 1234,    "I_L1  pool = %u", mdcu_get_u16(POOL_BASE + 5));
    CHECK(mdcu_get_u16(POOL_BASE + 6) == 5002,    "FREQ  pool = %u", mdcu_get_u16(POOL_BASE + 6));
    CHECK(d.error_count == 0, "no read errors (%u)", d.error_count);

    double v;
    CHECK(dlc_get_last_value(0, &v) == 0 && v == 1234567.0, "last value E_IMP = %.0f", v);

    /* A second poll cycle on the same association must also work. */
    uint32_t before = d.success_count;
    usleep(250 * 1000);
    dlc_poll_all();
    dlc_get_data(&d);
    CHECK(d.success_count >= before + 5, "second poll cycle (%u -> %u good reads)",
          before, d.success_count);

    struct timespec mono;
    clock_gettime(CLOCK_MONOTONIC, &mono);
    uint32_t age = (uint32_t)mono.tv_sec - mdcu_get_u32(MDCU_SYS_DLM_ALIVE_SEC);
    CHECK(age <= 2, "liveness stamp is fresh (%u s old)", age);

    dlc_deinit();
    CHECK(!dlc_is_connected(), "disconnected after dlc_deinit");
    CHECK(mdcu_get_u32(MDCU_SYS_DLM_ALIVE_SEC) == 0, "liveness stamp cleared on stop");
    return fails ? 1 : 0;
}
