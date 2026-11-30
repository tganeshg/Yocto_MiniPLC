/* Test helper: reads plc-runtime's status, and plays the tag publisher and driver.
 *   rt_tool status | cell N... | publish | tag ID VALUE | fail ID | get ID | reg ADDR */
#include "plc_shm.h"

#include <mdcu_pool.h>
#include <mdcu_tag.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static mdcu_tag_desc_t tag(const char *id, const char *src, int type, uint32_t addr)
{
    mdcu_tag_desc_t d;
    memset(&d, 0, sizeof(d));
    snprintf(d.id, sizeof(d.id), "%s", id);
    snprintf(d.source, sizeof(d.source), "%s", src);
    d.type = (uint8_t)type;
    d.address = addr;
    d.scale = 1;
    d.count = 1;
    d.stale_ms = 2000;
    return d;
}

int main(int argc, char **argv)
{
    const char *c = argc > 1 ? argv[1] : "";
    if (!strcmp(c, "status") || !strcmp(c, "cell")) {
        plc_shm_t *s = plc_shm_open(false);
        plc_status_t st;
        if (!s || !plc_shm_status(s, &st)) { printf("{}\n"); return 1; }
        if (!strcmp(c, "cell")) {
            uint16_t ix[16];
            plc_cell_t v[16];
            unsigned n = 0;
            for (int i = 2; i < argc && n < 16; i++) ix[n++] = (uint16_t)atoi(argv[i]);
            if (!plc_shm_cells(s, ix, v, n)) return 1;
            for (unsigned i = 0; i < n; i++) printf("%lld ", (long long)v[i].i);
            printf("\n");
            return 0;
        }
        printf("{\"state\":%u,\"fault\":%u,\"prog\":\"%s\",\"line\":%u,\"cycles\":%llu,\"scans\":%llu,\"missed\":%llu,"
               "\"crashes\":%u,\"dout\":%u,\"scan_us\":%u,\"late_max\":%u,\"math\":%u,\"crc\":%u,\"realtime\":%u,\"gpio\":%u}\n",
               st.state, st.fault, st.fault_prog, st.fault_line, (unsigned long long)st.cycles, (unsigned long long)st.scans,
               (unsigned long long)st.missed, st.crashes, st.dout, st.scan_us, st.late_max_us, st.math_errors, st.image_crc,
               st.realtime, st.gpio_ok);
        return 0;
    }
    if (mdcu_pool_open() != 0) return 1;
    if (!strcmp(c, "publish")) {
        mdcu_tag_desc_t d[12];
        unsigned n = 0;
        d[n++] = tag("meter1.p_imp", "dlms", MDCU_TT_U32, 6100);
        d[n++] = tag("modbus1.temp", "modbus", MDCU_TT_F32, 6200);
        d[n++] = tag("io.di1", "io", MDCU_TT_BOOL, 5000);
        d[n++] = tag("io.do1", "io", MDCU_TT_BOOL, 5010);
        d[n++] = tag("plc.state", "plc", MDCU_TT_U16, 60);
        d[n++] = tag("plc.level", "plc", MDCU_TT_F32, 48000);
        d[n++] = tag("plc.count", "plc", MDCU_TT_I32, 48004);
        return mdcu_tags_publish(d, n, NULL) ? 2 : 0;
    }
    mdcu_tag_ref_t r;
    if (!strcmp(c, "reg") && argc > 2) { printf("%u\n", mdcu_get_u16((uint32_t)atoi(argv[2]))); return 0; }
    if (argc < 3 || mdcu_tag_find(argv[2], &r) != 0) return 3;
    if (!strcmp(c, "fail")) return mdcu_tag_fail(&r, MDCU_R_NO_CONNECTION) ? 4 : 0;
    if (!strcmp(c, "tag") && argc > 3) {
        uint16_t w[2];
        uint32_t u = (uint32_t)atol(argv[3]);
        float f = (float)atof(argv[3]);
        if (!strcmp(argv[2], "modbus1.temp")) memcpy(&u, &f, 4);
        w[0] = (uint16_t)u;
        w[1] = (uint16_t)(u >> 16);
        return mdcu_tag_write(&r, w, 2) ? 5 : 0;
    }
    mdcu_tag_val_t v;
    if (mdcu_tag_read(&r, 0, &v) != 0) return 6;
    printf("%g %s\n", v.value, mdcu_quality_name(v.quality));
    return 0;
}
