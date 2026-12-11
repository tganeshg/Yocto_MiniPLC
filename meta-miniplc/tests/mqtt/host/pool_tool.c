/* Plays the drivers for the MQTT host test: creates a test tag table in its
 * own pool and changes values on command, one command per line on stdin:
 *   set <id> <word>...   good value (raw words, low word first)
 *   fail <id> <reason>   bad (1 = no-connection)
 *   reg <addr> <word>... raw registers
 *   more                 republish the table with one more tag (meter1.current)
 *   drop                 republish the table without the modbus1.* tags
 *   unit <id> <unit>     republish the table with another unit for that tag
 *   get <addr> <n>       "ok" and n raw registers
 *   tag <id>             "ok <value> <quality>"
 * Answers "ok" or "error ..." per line. */
#include <mdcu_pool.h>
#include <mdcu_regmap.h>
#include <mdcu_tag.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static mdcu_tag_desc_t T[24];
static uint32_t n;

static void add(const char *id, mdcu_tag_type_t type, uint32_t addr, const char *unit, double scale,
                uint32_t stale_ms, uint16_t count, uint16_t str_words, const char *source)
{
    mdcu_tag_desc_t *d = &T[n++];
    memset(d, 0, sizeof(*d));
    snprintf(d->id, sizeof(d->id), "%s", id);
    snprintf(d->label, sizeof(d->label), "%s", id);
    snprintf(d->unit, sizeof(d->unit), "%s", unit);
    snprintf(d->source, sizeof(d->source), "%s", source);
    d->scale = scale;
    d->address = addr;
    d->stale_ms = stale_ms;
    d->origin = mdcu_tag_origin("test:%s", id);
    d->count = count;
    d->str_words = str_words;
    d->type = (uint8_t)type;
}

static int publish(void)
{
    uint32_t bad = 0;
    if (mdcu_tags_publish(T, n, &bad) != 0) { printf("error publish %u: %s\n", bad, strerror(errno)); return -1; }
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (mdcu_pool_open() != 0) { printf("error pool: %s\n", strerror(errno)); return 1; }
    add("io.di1", MDCU_TT_BOOL, 5000, "", 1, 60000, 1, 0, "plc");
    add("meter1.voltage", MDCU_TT_F32, 6000, "V", 1, 2000, 1, 0, "dlms");
    snprintf(T[n - 1].label, sizeof(T[0].label), "Voltage L1");
    add("meter1.energy", MDCU_TT_U32, 6002, "kWh", 0.1, 60000, 1, 0, "dlms");
    add("meter1.name", MDCU_TT_STR, 6020, "", 1, 60000, 1, 4, "dlms");
    add("modbus1.level", MDCU_TT_I16, 6010, "%", 1, 60000, 1, 0, "modbus");
    add("modbus1.status", MDCU_TT_U16, 6011, "", 1, 60000, 1, 0, "modbus");
    add("modbus1.temp", MDCU_TT_F32, 6012, "C", 1, 60000, 1, 0, "modbus");
    add("plc.arr", MDCU_TT_U16, 6030, "", 1, 60000, 3, 0, "plc");
    add("mqtt.connected", MDCU_TT_BOOL, MDCU_SYS_MQT_CONNECTED, "", 1, 5000, 1, 0, "mqtt");
    add("mqtt.sent", MDCU_TT_U32, MDCU_SYS_MQT_SENT, "", 1, 5000, 1, 0, "mqtt");
    add("mqtt.buffered", MDCU_TT_U16, MDCU_SYS_MQT_BUFFERED, "", 1, 5000, 1, 0, "mqtt");
    add("mqtt.dropped", MDCU_TT_U32, MDCU_SYS_MQT_DROPPED, "", 1, 5000, 1, 0, "mqtt");
    add("mqtt.spb_connected", MDCU_TT_BOOL, MDCU_SYS_SPB_CONNECTED, "", 1, 5000, 1, 0, "mqtt");
    add("mqtt.spb_sent", MDCU_TT_U32, MDCU_SYS_SPB_SENT, "", 1, 5000, 1, 0, "mqtt");
    add("mqtt.spb_buffered", MDCU_TT_U16, MDCU_SYS_SPB_BUFFERED, "", 1, 5000, 1, 0, "mqtt");
    add("mqtt.spb_dropped", MDCU_TT_U32, MDCU_SYS_SPB_DROPPED, "", 1, 5000, 1, 0, "mqtt");
    if (publish()) return 1;
    printf("ok ready\n");

    char line[512];
    while (fgets(line, sizeof(line), stdin)) {
        char *tok = strtok(line, " \n"), *id;
        if (!tok) continue;
        if (!strcmp(tok, "quit")) break;
        if (!strcmp(tok, "unit")) {
            char *tid = strtok(NULL, " \n"), *u = strtok(NULL, " \n");
            for (uint32_t i = 0; tid && u && i < n; i++)
                if (!strcmp(T[i].id, tid)) snprintf(T[i].unit, sizeof(T[i].unit), "%s", u);
            if (!publish()) printf("ok\n");
            continue;
        }
        if (!strcmp(tok, "drop")) {
            uint32_t k = 0;
            for (uint32_t i = 0; i < n; i++)
                if (strncmp(T[i].id, "modbus1.", 8)) T[k++] = T[i];
            n = k;
            if (!publish()) printf("ok\n");
            continue;
        }
        if (!strcmp(tok, "more")) {
            add("meter1.current", MDCU_TT_F32, 6040, "A", 1, 60000, 1, 0, "dlms");
            if (!publish()) printf("ok\n");
            continue;
        }
        uint16_t w[64];
        uint32_t k = 0;
        id = strtok(NULL, " \n");
        if (!strcmp(tok, "get") && id) {
            char *a = strtok(NULL, " \n");
            uint32_t cnt = a ? (uint32_t)atoi(a) : 1;
            if (cnt > 64 || mdcu_read_block((uint32_t)strtoul(id, NULL, 0), w, cnt) != 0) { printf("error get\n"); continue; }
            printf("ok");
            for (uint32_t i = 0; i < cnt; i++) printf(" %u", w[i]);
            printf("\n");
            continue;
        }
        if (!strcmp(tok, "tag") && id) {
            mdcu_tag_ref_t r;
            mdcu_tag_val_t v;
            if (mdcu_tag_find(id, &r) != 0 || mdcu_tag_read(&r, 0, &v) != 0) { printf("error tag\n"); continue; }
            printf("ok %.12g %s\n", v.value, mdcu_quality_name(v.quality));
            continue;
        }
        for (char *a; (a = strtok(NULL, " \n")) && k < 64;) w[k++] = (uint16_t)strtoul(a, NULL, 0);
        int rc = -1;
        mdcu_tag_ref_t r;
        if (!strcmp(tok, "reg") && id) rc = mdcu_write_block((uint32_t)strtoul(id, NULL, 0), w, k);
        else if (id && mdcu_tag_find(id, &r) == 0) {
            if (!strcmp(tok, "set")) rc = mdcu_tag_write(&r, w, k);
            else if (!strcmp(tok, "fail")) rc = mdcu_tag_fail(&r, (mdcu_reason_t)(k ? w[0] : 1));
        }
        if (rc == 0) printf("ok\n");
        else printf("error %s %s\n", tok, strerror(errno));
    }
    return 0;
}
