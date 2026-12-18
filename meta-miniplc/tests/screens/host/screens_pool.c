/* Plays the drivers for the Screens display test: publishes a tag table in its own pool
 * (run it with a private /dev/shm) and writes values.
 *   screens_pool SECONDS [stopped]
 * modbus1.level moves for SECONDS (a slow wave, for the trend), modbus1.flow is written
 * once and goes stale after 2 s, modbus1.temp has no connection. "stopped": plc.running is 0. */
#include <mdcu_pool.h>
#include <mdcu_tag.h>

#include <errno.h>
#include <stdbool.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static mdcu_tag_desc_t T[16];
static uint32_t n;

static void add(const char *id, const char *label, mdcu_tag_type_t type, uint32_t addr, const char *unit,
                uint32_t stale_ms, uint16_t str_words)
{
    mdcu_tag_desc_t *d = &T[n++];
    memset(d, 0, sizeof(*d));
    snprintf(d->id, sizeof(d->id), "%s", id);
    snprintf(d->label, sizeof(d->label), "%s", label);
    snprintf(d->unit, sizeof(d->unit), "%s", unit);
    snprintf(d->source, sizeof(d->source), "%s", !strncmp(id, "plc.", 4) || !strncmp(id, "io.", 3) ? "plc" : "modbus");
    d->scale = 1;
    d->address = addr;
    d->stale_ms = stale_ms;
    d->origin = mdcu_tag_origin("screens-test:%s", id);
    d->count = 1;
    d->str_words = str_words;
    d->type = (uint8_t)type;
}

static int put(const char *id, double x)
{
    mdcu_tag_ref_t r;
    mdcu_tag_desc_t d;
    uint16_t w[4];
    unsigned k = 1;
    if (mdcu_tag_find(id, &r) != 0 || mdcu_tag_desc(&r, &d) != 0) { fprintf(stderr, "no tag %s\n", id); return -1; }
    if (d.type == MDCU_TT_F32) { float f = (float)x; uint32_t u; memcpy(&u, &f, 4); w[0] = (uint16_t)u; w[1] = (uint16_t)(u >> 16); k = 2; }
    else w[0] = (uint16_t)(int)x;
    return mdcu_tag_write(&r, w, k);
}

static int put_str(const char *id, const char *s)
{
    mdcu_tag_ref_t r;
    uint16_t w[8] = { 0 };
    for (size_t i = 0; s[i] && i < 16; i++) w[i / 2] |= (uint16_t)((unsigned char)s[i] << (8 * (i % 2)));
    return mdcu_tag_find(id, &r) == 0 ? mdcu_tag_write(&r, w, 8) : -1;
}

int main(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 5;
    bool stopped = argc > 2 && !strcmp(argv[2], "stopped");
    if (mdcu_pool_open() != 0) { perror("pool"); return 1; }
    add("modbus1.level", "Tank level", MDCU_TT_F32, 6000, "m", 600000, 0);
    add("modbus1.flow", "Flow", MDCU_TT_F32, 6002, "m3/h", 2000, 0);
    add("modbus1.temp", "Water temperature", MDCU_TT_F32, 6004, "\xc2\xb0" "C", 600000, 0);
    add("meter1.p_imp", "Power", MDCU_TT_F32, 6006, "kW", 600000, 0);
    add("meter1.id", "Meter", MDCU_TT_STR, 6010, "", 600000, 8);
    add("io.do1", "Pump 1", MDCU_TT_BOOL, 5004, "", 600000, 0);
    add("io.do2", "Pump 2", MDCU_TT_BOOL, 5005, "", 600000, 0);
    add("plc.running", "PLC running", MDCU_TT_BOOL, 48100, "", 600000, 0);
    add("plc.run_p2", "Run pump 2", MDCU_TT_BOOL, 48000, "", 600000, 0);
    add("plc.setpoint", "Set point", MDCU_TT_F32, 48002, "m", 600000, 0);
    add("plc.count", "Count", MDCU_TT_U16, 48004, "", 600000, 0);
    uint32_t bad;
    if (mdcu_tags_publish(T, n, &bad) != 0) { fprintf(stderr, "publish %u: %s\n", bad, strerror(errno)); return 1; }
    put("modbus1.flow", 14.0);
    put("meter1.p_imp", 63.5);
    put_str("meter1.id", "LGZ-88214");
    put("io.do1", 1);
    put("io.do2", 0);
    put("plc.running", stopped ? 0 : 1);
    put("plc.run_p2", 0);
    put("plc.setpoint", 3.5);
    put("plc.count", 7);
    mdcu_tag_ref_t r;
    if (mdcu_tag_find("modbus1.temp", &r) == 0) mdcu_tag_fail(&r, MDCU_R_NO_CONNECTION);
    printf("ready\n");
    fflush(stdout);
    for (int i = 0; i < secs * 20; i++) {
        put("modbus1.level", 2.5 + 1.5 * sin(i / 12.0));
        usleep(50000);
    }
    return 0;
}
