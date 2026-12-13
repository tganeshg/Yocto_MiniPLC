#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tag_registry.h"
#include "paths.h"
#include "dlms_origin.h"
#include "modbus_config.h"

#include <mdcu_pool.h>
#include <mdcu_regmap.h>
#include <mdcu_tag.h>

#include <json-c/json.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_EDITS       1024
#define STALE_MIN_MS    10000U     /* default staleMs: 3 polls, at least this */
#define STALE_LIMIT_MS  86400000   /* largest staleMs a user may set */
#define NAME_MAX_LEN    39

const tag_sys_t tag_registry_sys[] = {
    { MDCU_SYS_CPU_TEMP_MILLIC, "sys.cpu_temp",  "CPU temperature", MDCU_TT_I32, 0.001, "\u00b0C", "" },
    { MDCU_SYS_UPTIME_SEC,      "sys.uptime",    "Uptime",          MDCU_TT_U32, 1.0,   "s",    "Since power-on" },
    { MDCU_SYS_EPOCH,           "sys.epoch",     "Clock",           MDCU_TT_U32, 1.0,   "s",    "Seconds since 1970 (UTC)" },
    { MDCU_SYS_HEARTBEAT,       "sys.heartbeat", "Heartbeat",       MDCU_TT_U16, 1.0,   "",     "Counts up while the HMI runs" },
};
/* Not listed by /api/regmap: written by plc-runtime. */
static const tag_sys_t k_plc[] = {
    { MDCU_IO_DI + 0, "io.di1", "Digital input 1",  MDCU_TT_BOOL, 1.0, "", "" },
    { MDCU_IO_DI + 1, "io.di2", "Digital input 2",  MDCU_TT_BOOL, 1.0, "", "" },
    { MDCU_IO_DI + 2, "io.di3", "Digital input 3",  MDCU_TT_BOOL, 1.0, "", "" },
    { MDCU_IO_DI + 3, "io.di4", "Digital input 4",  MDCU_TT_BOOL, 1.0, "", "" },
    { MDCU_IO_DO + 0, "io.do1", "Digital output 1", MDCU_TT_BOOL, 1.0, "", "As driven by the PLC" },
    { MDCU_IO_DO + 1, "io.do2", "Digital output 2", MDCU_TT_BOOL, 1.0, "", "As driven by the PLC" },
    { MDCU_IO_DO + 2, "io.do3", "Digital output 3", MDCU_TT_BOOL, 1.0, "", "As driven by the PLC" },
    { MDCU_IO_DO + 3, "io.do4", "Digital output 4", MDCU_TT_BOOL, 1.0, "", "As driven by the PLC" },
    { MDCU_SYS_PLC_STATE,       "plc.state",       "PLC state",        MDCU_TT_U16,  1.0, "",   "0 stop, 1 run, 2 fault" },
    { MDCU_SYS_PLC_RUNNING,     "plc.running",     "PLC running",      MDCU_TT_BOOL, 1.0, "",   "" },
    { MDCU_SYS_PLC_SCAN_US,     "plc.scan_us",     "Scan time",        MDCU_TT_U32,  1.0, "\u00b5s", "" },
    { MDCU_SYS_PLC_SCAN_MAX_US, "plc.scan_max_us", "Longest scan",     MDCU_TT_U32,  1.0, "\u00b5s", "" },
    { MDCU_SYS_PLC_LATE_MAX_US, "plc.late_max_us", "Latest scan start", MDCU_TT_U32, 1.0, "\u00b5s", "How late a scan ever started" },
    { MDCU_SYS_PLC_MISSED,      "plc.missed",      "Missed cycles",    MDCU_TT_U32,  1.0, "",   "" },
    { MDCU_SYS_PLC_MATH_ERRORS, "plc.math_errors", "Calculation errors", MDCU_TT_U32, 1.0, "",  "Division by zero and similar" },
    /* written by mqtt-publisher, stale when it is off or stopped */
    { MDCU_SYS_MQT_CONNECTED,   "mqtt.connected",  "MQTT connected",   MDCU_TT_BOOL, 1.0, "",   "Connected to the broker" },
    { MDCU_SYS_MQT_SENT,        "mqtt.sent",       "MQTT messages sent", MDCU_TT_U32, 1.0, "",  "Acknowledged by the broker since start" },
    { MDCU_SYS_MQT_BUFFERED,    "mqtt.buffered",   "MQTT buffered",    MDCU_TT_U16,  1.0, "",   "Waiting for the broker, of 1024" },
    { MDCU_SYS_MQT_DROPPED,     "mqtt.dropped",    "MQTT dropped",     MDCU_TT_U32,  1.0, "",   "Lost because the buffer was full" },
    { MDCU_SYS_SPB_CONNECTED,   "mqtt.spb_connected", "Sparkplug connected", MDCU_TT_BOOL, 1.0, "", "Sparkplug B link connected to the broker" },
    { MDCU_SYS_SPB_SENT,        "mqtt.spb_sent",   "Sparkplug messages sent", MDCU_TT_U32, 1.0, "", "Sparkplug DATA messages sent since start" },
    { MDCU_SYS_SPB_BUFFERED,    "mqtt.spb_buffered", "Sparkplug buffered", MDCU_TT_U16, 1.0, "", "Sparkplug DATA waiting for the broker, of 1024" },
    { MDCU_SYS_SPB_DROPPED,     "mqtt.spb_dropped", "Sparkplug dropped", MDCU_TT_U32, 1.0, "",  "Sparkplug DATA lost because the buffer was full" },
};
const size_t tag_registry_sys_count = sizeof(tag_registry_sys) / sizeof(tag_registry_sys[0]);
/* Written by sensor-reader: a DHT11 read every 2 s, often missing reads; it turns the
 * tags bad after about 30 s without a good one, so stale comes after that. */
static const tag_sys_t k_sensor[] = {
    { MDCU_IO_TEMP1, "io.temp1", "Temperature 1", MDCU_TT_I16, 0.1, "\u00b0C", "DHT11 sensor on the board" },
    { MDCU_IO_RH1,   "io.rh1",   "Humidity 1",    MDCU_TT_U16, 0.1, "%RH", "DHT11 sensor on the board" },
};
#define SENSOR_STALE_MS 45000U

typedef struct {
    mdcu_tag_desc_t d;
    bool            enabled;
    char            desc[TAG_DESCRIPTION_LEN];
} rtag_t;

/* Everything below s_lock. Static because 512 of them are too big for a stack. */
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static rtag_t          s_tag[MDCU_TAG_MAX];       /* as published */
static uint32_t        s_n;
static rtag_t          s_work[MDCU_TAG_MAX];
static struct stat     s_seen[4];

static const char *const k_file[4] = {
    MINIPLC_DLMS_MASTER_CFG, MINIPLC_MODBUS_MASTER_CFG, MINIPLC_TAGS_CFG, MINIPLC_PLC_APPLIED
};

/* ===== small helpers =================================================== */

static struct json_object *load_json(const char *path)
{
    struct json_object *root = NULL;
    struct json_tokener *tok;
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz > 0 && sz <= 4 * 1024 * 1024) {
        fseek(f, 0, SEEK_SET);
        char *buf = malloc((size_t)sz + 1);
        if (buf) {
            size_t rd = fread(buf, 1, (size_t)sz, f);
            buf[rd] = 0;
            tok = json_tokener_new_ex(64);        /* PLC projects nest deeply */
            if (tok) {
                root = json_tokener_parse_ex(tok, buf, (int)rd + 1);
                json_tokener_free(tok);
            }
            free(buf);
        }
    }
    fclose(f);
    if (root && !json_object_is_type(root, json_type_object)) {
        json_object_put(root);
        root = NULL;
    }
    if (!root)
        fprintf(stderr, "[TAGS] %s is not valid JSON, ignored\n", path);
    return root;
}

int tag_write_file(const char *path, const char *text, int mode)
{
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    (void)mkdir("/etc/plc", 0755);
    (void)unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, (mode_t)mode);
    if (fd < 0) return -1;

    size_t len = strlen(text), off = 0;
    int e = 0;
    while (off < len) {
        ssize_t w = write(fd, text + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { e = w < 0 ? errno : EIO; break; }
        off += (size_t)w;
    }
    if (!e && fchmod(fd, (mode_t)mode) != 0) e = errno;
    if (!e && fsync(fd) != 0) e = errno;
    if (close(fd) != 0 && !e) e = errno;
    if (!e && rename(tmp, path) != 0) e = errno;
    if (e) {
        (void)unlink(tmp);
        errno = e;
        return -1;
    }
    int dir = open("/etc/plc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) { (void)fsync(dir); close(dir); }
    return 0;
}

static struct json_object *get_obj(struct json_object *o, const char *key, enum json_type t)
{
    struct json_object *j = NULL;
    return o && json_object_object_get_ex(o, key, &j) && json_object_is_type(j, t) ? j : NULL;
}
static const char *get_str(struct json_object *o, const char *key, const char *dflt)
{
    struct json_object *j = get_obj(o, key, json_type_string);
    return j ? json_object_get_string(j) : dflt;
}
static int get_int(struct json_object *o, const char *key, int dflt)
{
    struct json_object *j = NULL;
    return o && json_object_object_get_ex(o, key, &j) ? json_object_get_int(j) : dflt;
}
static double get_num(struct json_object *o, const char *key, double dflt)
{
    struct json_object *j = NULL;
    return o && json_object_object_get_ex(o, key, &j) ? json_object_get_double(j) : dflt;
}
static bool get_bool(struct json_object *o, const char *key, bool dflt)
{
    struct json_object *j = NULL;
    return o && json_object_object_get_ex(o, key, &j) ? json_object_get_boolean(j) != 0 : dflt;
}

/* Length of the valid UTF-8 character at s, 0 if there is none. */
static size_t utf8_len(const unsigned char *s)
{
    size_t n = s[0] < 0x80 ? 1 : (s[0] & 0xE0) == 0xC0 && s[0] >= 0xC2 ? 2
             : (s[0] & 0xF0) == 0xE0 ? 3 : (s[0] & 0xF8) == 0xF0 && s[0] <= 0xF4 ? 4 : 0;
    for (size_t i = 1; i < n; i++)
        if ((s[i] & 0xC0) != 0x80) return 0;
    return n;
}
/* Copy whole, printable characters only, as many as fit. */
static void copy_text(char *dst, size_t size, const char *src)
{
    size_t k = 0;
    for (const unsigned char *s = (const unsigned char *)src; *s; ) {
        size_t n = utf8_len(s);
        if (n == 0) { s++; continue; }
        if (k + n >= size) break;
        if (n > 1 || (*s >= 0x20 && *s != 0x7F)) { memcpy(dst + k, s, n); k += n; }
        s += n;
    }
    dst[k] = '\0';
}
static bool text_ok(const char *s, size_t max)
{
    if (strlen(s) > max) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        size_t n = utf8_len(p);
        if (n == 0 || (n == 1 && (*p < 0x20 || *p == 0x7F))) return false;
        p += n;
    }
    return true;
}

static bool device_ok(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= TAG_DEVICE_LEN || !strcmp(s, "sys") || !strcmp(s, "plc") || !strcmp(s, "io") || !strcmp(s, "mqtt") || !(s[0] >= 'a' && s[0] <= 'z'))
        return false;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_')) return false;
    return true;
}
static void device_of(struct json_object *doc, const char *dflt, char out[TAG_DEVICE_LEN])
{
    const char *s = get_str(get_obj(doc, "connection", json_type_object), "deviceName", dflt);
    snprintf(out, TAG_DEVICE_LEN, "%s", device_ok(s) ? s : dflt);
}

/* "Voltage L1 (V)" -> "voltage_l1_v". May come out empty. */
static void slug(const char *s, char out[NAME_MAX_LEN + 1])
{
    size_t k = 0;
    bool gap = false;
    for (; *s && k < NAME_MAX_LEN; s++) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (gap && k > 0) {
                if (k + 1 >= NAME_MAX_LEN) break;
                out[k++] = '_';
            }
            out[k++] = c;
            gap = false;
        } else {
            gap = true;
        }
    }
    out[k] = '\0';
}

static int type_of(const char *dt)
{
    static const struct { const char *n; int t; } k[] = {
        { "bool", MDCU_TT_BOOL }, { "bit", MDCU_TT_BOOL },
        { "uint16", MDCU_TT_U16 }, { "int16", MDCU_TT_I16 },
        { "uint32", MDCU_TT_U32 }, { "int32", MDCU_TT_I32 },
        { "uint64", MDCU_TT_U64 }, { "int64", MDCU_TT_I64 },
        { "float32", MDCU_TT_F32 }, { "float64", MDCU_TT_F64 },
        { "string", MDCU_TT_STR },
    };
    for (size_t i = 0; dt && i < sizeof(k) / sizeof(k[0]); i++)
        if (!strcmp(dt, k[i].n)) return k[i].t;
    return -1;
}

/* ===== from settings to tags =========================================== */

static void tag_init(rtag_t *t, const char *device, const char *name, const char *source,
                     uint32_t poll_ms)
{
    memset(t, 0, sizeof(*t));
    snprintf(t->d.id, sizeof(t->d.id), "%s.%s", device, name);
    snprintf(t->d.source, sizeof(t->d.source), "%s", source);
    t->d.scale    = 1.0;
    t->d.count    = 1;
    t->d.stale_ms = poll_ms > STALE_MIN_MS / 3 ? poll_ms * 3 : STALE_MIN_MS;
    t->enabled    = true;
}
static uint32_t poll_of(struct json_object *doc, int dflt)
{
    int ms = get_int(get_obj(doc, "connection", json_type_object), "pollMs", dflt);
    return ms < 0 ? 0 : ms > 3600000 ? 3600000U : (uint32_t)ms;
}

/* Tags of a DLMS / Modbus document, in order, at most max. */
static uint32_t from_dlms(struct json_object *doc, rtag_t *out, uint32_t max)
{
    char dev[TAG_DEVICE_LEN], name[NAME_MAX_LEN + 1];
    device_of(doc, TAG_DLMS_DEVICE, dev);
    uint32_t poll = poll_of(doc, 2000), n = 0;
    struct json_object *c = get_obj(doc, "connection", json_type_object);
    struct json_object *arr = get_obj(doc, "reads", json_type_array);
    size_t cnt = arr ? json_object_array_length(arr) : 0;
    for (size_t i = 0; i < cnt && n < max; i++) {
        struct json_object *e = json_object_array_get_idx(arr, i);
        int type = type_of(get_str(e, "dataType", "uint32"));
        const char *obis = get_str(e, "obis", "");
        if (!json_object_is_type(e, json_type_object) || type < 0 || !obis[0] ||
            type == MDCU_TT_BOOL || type == MDCU_TT_STR)
            continue;
        const char *label = get_str(e, "name", "");
        int attr = get_int(e, "attribute", 2);
        slug(label, name);
        if (!name[0]) {
            char at[NAME_MAX_LEN + 1];
            if (attr == 2) snprintf(at, sizeof(at), "%s", obis);
            else           snprintf(at, sizeof(at), "%.30s a%d", obis, attr);
            slug(at, name);
        }
        rtag_t *t = &out[n++];
        tag_init(t, dev, name, "dlms", poll);
        copy_text(t->d.label, sizeof(t->d.label), label[0] ? label : obis);
        copy_text(t->d.unit, sizeof(t->d.unit), get_str(e, "unit", ""));
        t->d.type    = (uint8_t)type;
        t->d.address = (uint32_t)get_int(e, "poolAddress", MDCU_RNG_R_BASE);
        t->d.scale   = get_num(e, "multiplier", 1.0);
        t->d.origin  = dlc_origin(get_str(c, "ip", ""), (uint16_t)get_int(c, "port", 4059),
                                  (uint16_t)get_int(c, "clientAddress", 16),
                                  (unsigned)get_int(c, "serverAddress", 1), obis, (uint8_t)attr,
                                  !strcmp(get_str(e, "objectType", "register"), "data"));
        t->enabled   = get_bool(e, "enabled", true);
    }
    return n;
}

static uint32_t from_modbus(struct json_object *doc, rtag_t *out, uint32_t max)
{
    static mb_read_t r[MODBUS_MAX_READS];         /* s_lock is held */
    mb_conn_t conn;
    char dev[TAG_DEVICE_LEN], name[NAME_MAX_LEN + 1];
    int cnt = 0;
    device_of(doc, TAG_MODBUS_DEVICE, dev);
    mbc_parse(doc, &conn, r, MODBUS_MAX_READS, &cnt);
    uint32_t poll = conn.poll_ms > 3600000U ? 3600000U : conn.poll_ms, n = 0;
    for (int i = 0; i < cnt && n < max; i++) {
        const mb_read_t *e = &r[i];
        static const char *const fn[] = { "coil", "discrete", "input", "holding" };
        char where[64], bit[8] = "", un[16] = "";
        if (e->unit_id != 1) snprintf(un, sizeof(un), "u%u ", e->unit_id);
        if (e->dtype == MB_DT_BOOL && !mb_fn_is_bit(e->fn)) snprintf(bit, sizeof(bit), " b%u", e->bit_index);
        snprintf(where, sizeof(where), "%s%s %u%s", un, fn[e->fn], e->address, bit);
        slug(e->name, name);
        if (!name[0]) slug(where, name);

        rtag_t *t = &out[n++];
        tag_init(t, dev, name, "modbus", poll);
        copy_text(t->d.label, sizeof(t->d.label), e->name[0] ? e->name : where);
        t->d.type    = (uint8_t)mb_tag_type(e->dtype);
        t->d.address = e->pool_address;
        t->d.count   = e->quantity;
        t->d.origin  = mbc_origin(&conn, e);
        if (e->dtype == MB_DT_STR) t->d.str_words = (uint16_t)mb_elem_regs(e);
        else if (e->dtype != MB_DT_BOOL) t->d.scale = e->multiplier;
        t->enabled   = e->enabled;
    }
    return n;
}

/* The applied PLC project's own tags (compiler report, "plcTags"). */
static uint32_t from_plc(struct json_object *applied, rtag_t *out, uint32_t max)
{
    static const struct { const char *n; int t; } k[] = {
        { "bool", MDCU_TT_BOOL }, { "i16", MDCU_TT_I16 }, { "u16", MDCU_TT_U16 }, { "i32", MDCU_TT_I32 },
        { "u32", MDCU_TT_U32 }, { "i64", MDCU_TT_I64 }, { "f32", MDCU_TT_F32 }, { "f64", MDCU_TT_F64 },
    };
    struct json_object *arr = get_obj(get_obj(applied, "report", json_type_object), "plcTags", json_type_array);
    size_t cnt = arr ? json_object_array_length(arr) : 0;
    uint32_t n = 0;
    for (size_t i = 0; i < cnt && n < max; i++) {
        struct json_object *e = json_object_array_get_idx(arr, i);
        const char *id = get_str(e, "id", "");
        int type = -1, addr = get_int(e, "address", 0);
        for (size_t t = 0; t < sizeof(k) / sizeof(k[0]); t++)
            if (!strcmp(get_str(e, "type", ""), k[t].n)) type = k[t].t;
        if (strncmp(id, "plc.", 4) != 0 || type < 0 || addr < (int)MDCU_PLC_TAG_BASE) continue;
        rtag_t *t = &out[n++];
        tag_init(t, "plc", id + 4, "plc", 0);
        copy_text(t->d.label, sizeof(t->d.label), get_str(e, "label", id));
        copy_text(t->d.unit, sizeof(t->d.unit), get_str(e, "unit", ""));
        copy_text(t->desc, sizeof(t->desc), get_str(e, "description", ""));
        t->d.type    = (uint8_t)type;
        t->d.address = (uint32_t)addr;
        t->d.origin  = mdcu_tag_origin("plc %s", id);
    }
    return n;
}

/* ===== user edits ====================================================== */

static const char *const k_edit[] = { "label", "unit", "description", "scale", "offset", "staleMs" };

/* Check one field of an edit. Returns NULL or what is wrong. */
static const char *edit_bad(const char *key, struct json_object *v, const mdcu_tag_desc_t *d)
{
    bool text = !strcmp(key, "label") || !strcmp(key, "unit") || !strcmp(key, "description");
    if (text) {
        size_t max = key[0] == 'l' ? MDCU_TAG_LABEL_LEN - 1 : key[0] == 'u' ? MDCU_TAG_UNIT_LEN - 1
                                                                          : TAG_DESCRIPTION_LEN - 1;
        if (!json_object_is_type(v, json_type_string) ||
            (size_t)json_object_get_string_len(v) != strlen(json_object_get_string(v)) ||
            !text_ok(json_object_get_string(v), max))
            return "must be plain text and not too long";
        return NULL;
    }
    if (!json_object_is_type(v, json_type_int) && !json_object_is_type(v, json_type_double))
        return "must be a number";
    double x = json_object_get_double(v);
    if (!isfinite(x)) return "must be a number";
    if (!strcmp(key, "staleMs"))
        return x >= 100 && x <= STALE_LIMIT_MS && x == floor(x) ? NULL : "must be 100 to 86400000";
    if (d && (d->type == MDCU_TT_BOOL || d->type == MDCU_TT_STR))
        return "does not apply to this type";
    if (fabs(x) > 1e12) return "is too large";
    if (!strcmp(key, "scale")) return x != 0.0 ? NULL : "must not be 0";
    return !strcmp(key, "offset") ? NULL : "is not known";
}

static void apply_edit(rtag_t *t, struct json_object *ed)
{
    if (!json_object_is_type(ed, json_type_object)) return;
    for (size_t i = 0; i < sizeof(k_edit) / sizeof(k_edit[0]); i++) {
        struct json_object *v = NULL;
        if (!json_object_object_get_ex(ed, k_edit[i], &v) || !v || edit_bad(k_edit[i], v, &t->d))
            continue;
        switch (i) {
        case 0: copy_text(t->d.label, sizeof(t->d.label), json_object_get_string(v)); break;
        case 1: copy_text(t->d.unit, sizeof(t->d.unit), json_object_get_string(v)); break;
        case 2: copy_text(t->desc, sizeof(t->desc), json_object_get_string(v)); break;
        case 3: t->d.scale  = json_object_get_double(v); break;
        case 4: t->d.offset = json_object_get_double(v); break;
        case 5: t->d.stale_ms = (uint32_t)json_object_get_double(v); break;
        }
    }
}

/* The "tags" object of tags.json, never NULL. */
static struct json_object *edits_load(void)
{
    struct json_object *root = load_json(MINIPLC_TAGS_CFG), *out;
    struct json_object *tags = get_obj(root, "tags", json_type_object);
    out = tags ? json_object_get(tags) : json_object_new_object();
    if (root) json_object_put(root);
    return out;
}

/* ===== build and publish =============================================== */

static int rebuild_locked(void)
{
    uint32_t n = 0;
    for (int i = 0; i < 4; i++)
        if (stat(k_file[i], &s_seen[i]) != 0) memset(&s_seen[i], 0, sizeof(s_seen[i]));

    for (size_t i = 0; i < tag_registry_sys_count; i++) {
        const tag_sys_t *y = &tag_registry_sys[i];
        rtag_t *t = &s_work[n++];
        tag_init(t, "sys", strchr(y->id, '.') + 1, "sys", 1000);
        copy_text(t->d.label, sizeof(t->d.label), y->label);
        copy_text(t->d.unit, sizeof(t->d.unit), y->unit);
        copy_text(t->desc, sizeof(t->desc), y->description);
        t->d.type = (uint8_t)y->type;
        t->d.address = y->reg;
        t->d.scale = y->scale;
    }
    for (size_t i = 0; i < sizeof(k_plc) / sizeof(k_plc[0]); i++) {
        const tag_sys_t *y = &k_plc[i];
        const char *dot = strchr(y->id, '.');
        char dev[16];
        rtag_t *t = &s_work[n++];
        snprintf(dev, sizeof(dev), "%.*s", (int)(dot - y->id), y->id);
        tag_init(t, dev, dot + 1, dev, 0);
        copy_text(t->d.label, sizeof(t->d.label), y->label);
        copy_text(t->d.unit, sizeof(t->d.unit), y->unit);
        copy_text(t->desc, sizeof(t->desc), y->description);
        t->d.type = (uint8_t)y->type;
        t->d.address = y->reg;
        t->d.stale_ms = 5000;
    }
    for (size_t i = 0; i < sizeof(k_sensor) / sizeof(k_sensor[0]); i++) {
        const tag_sys_t *y = &k_sensor[i];
        rtag_t *t = &s_work[n++];
        tag_init(t, "io", strchr(y->id, '.') + 1, "io", 0);
        copy_text(t->d.label, sizeof(t->d.label), y->label);
        copy_text(t->d.unit, sizeof(t->d.unit), y->unit);
        copy_text(t->desc, sizeof(t->desc), y->description);
        t->d.type = (uint8_t)y->type;
        t->d.address = y->reg;
        t->d.scale = y->scale;
        t->d.stale_ms = SENSOR_STALE_MS;
    }
    struct json_object *doc;
    if ((doc = load_json(MINIPLC_PLC_APPLIED)) != NULL) {
        n += from_plc(doc, s_work + n, MDCU_TAG_MAX - n);
        json_object_put(doc);
    }
    if ((doc = load_json(MINIPLC_DLMS_MASTER_CFG)) != NULL) {
        n += from_dlms(doc, s_work + n, MDCU_TAG_MAX - n);
        json_object_put(doc);
    }
    if ((doc = load_json(MINIPLC_MODBUS_MASTER_CFG)) != NULL) {
        n += from_modbus(doc, s_work + n, MDCU_TAG_MAX - n);
        json_object_put(doc);
    }

    struct json_object *edits = edits_load();
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; i++) {
        rtag_t t = s_work[i];
        if (!t.enabled) continue;
        if (!isfinite(t.d.scale) || t.d.scale == 0.0) t.d.scale = 1.0;
        /* Saving refuses repeated names; an older or hand-made file may have them. */
        char base[MDCU_TAG_ID_LEN];
        snprintf(base, sizeof(base), "%s", t.d.id);
        for (unsigned k = 2, again = 1; again; ) {
            again = 0;
            for (uint32_t j = 0; j < m; j++)
                if (!strcmp(s_work[j].d.id, t.d.id)) { again = 1; break; }
            if (again) snprintf(t.d.id, sizeof(t.d.id), "%.58s_%u", base, k++ % 1000U);
        }
        struct json_object *ed = NULL;
        if (json_object_object_get_ex(edits, t.d.id, &ed)) apply_edit(&t, ed);
        s_work[m++] = t;          /* m <= i: already copied */
    }
    json_object_put(edits);

    static mdcu_tag_desc_t d[MDCU_TAG_MAX];
    for (uint32_t i = 0; i < m; i++) d[i] = s_work[i].d;
    uint32_t bad = 0;
    while (mdcu_tags_publish(d, m, &bad) != 0) {
        if ((errno != EINVAL && errno != EEXIST) || bad >= m) {
            fprintf(stderr, "[TAGS] publish failed: %s\n", strerror(errno));
            memset(s_seen, 0xFF, sizeof(s_seen));       /* try again at the next poll */
            return -1;
        }
        /* One impossible tag (hand-made file) must not cost all the others. */
        fprintf(stderr, "[TAGS] %s cannot be published, left out\n", d[bad].id);
        memmove(&d[bad], &d[bad + 1], (m - bad - 1) * sizeof(d[0]));
        memmove(&s_work[bad], &s_work[bad + 1], (m - bad - 1) * sizeof(s_work[0]));
        m--;
    }
    memcpy(s_tag, s_work, m * sizeof(s_tag[0]));
    s_n = m;
    fprintf(stderr, "[TAGS] %u tags published\n", m);
    return (int)m;
}

int tag_registry_rebuild(void)
{
    pthread_mutex_lock(&s_lock);
    int rc = rebuild_locked();
    pthread_mutex_unlock(&s_lock);
    return rc;
}

void tag_registry_poll(void)
{
    pthread_mutex_lock(&s_lock);
    bool changed = false;
    for (int i = 0; i < 4 && !changed; i++) {
        struct stat st;
        if (stat(k_file[i], &st) != 0) memset(&st, 0, sizeof(st));
        changed = st.st_ino != s_seen[i].st_ino || st.st_size != s_seen[i].st_size ||
                  st.st_mtim.tv_sec != s_seen[i].st_mtim.tv_sec ||
                  st.st_mtim.tv_nsec != s_seen[i].st_mtim.tv_nsec;
    }
    if (changed) (void)rebuild_locked();
    pthread_mutex_unlock(&s_lock);
}

/* ===== checks before saving ============================================ */

static int check(struct json_object *doc, bool dlms, char *err, size_t en)
{
    const char *dflt = dlms ? TAG_DLMS_DEVICE : TAG_MODBUS_DEVICE;
    const char *odflt = dlms ? TAG_MODBUS_DEVICE : TAG_DLMS_DEVICE;
    struct json_object *c = get_obj(doc, "connection", json_type_object), *j = NULL;
    if (c && json_object_object_get_ex(c, "deviceName", &j) &&
        (!json_object_is_type(j, json_type_string) || !device_ok(json_object_get_string(j)))) {
        snprintf(err, en, "connection.deviceName invalid (a-z first, then a-z 0-9 _, max %d, not \"sys\", \"plc\" or \"io\")",
                 TAG_DEVICE_LEN - 1);
        return -1;
    }

    int rc = -1;
    struct json_object *plc = NULL;
    pthread_mutex_lock(&s_lock);              /* for s_work */
    struct json_object *other = load_json(dlms ? MINIPLC_MODBUS_MASTER_CFG : MINIPLC_DLMS_MASTER_CFG);
    char dev[TAG_DEVICE_LEN], odev[TAG_DEVICE_LEN];
    device_of(doc, dflt, dev);
    device_of(other, odflt, odev);
    if (!strcmp(dev, odev)) {
        snprintf(err, en, "connection.deviceName \"%s\" is already used by %s", dev, dlms ? "Modbus" : "DLMS");
        goto out;
    }

    uint32_t n = dlms ? from_dlms(doc, s_work, MDCU_TAG_MAX) : from_modbus(doc, s_work, MDCU_TAG_MAX);
    for (uint32_t i = 0; i < n; i++) {
        if (!isfinite(s_work[i].d.scale) || s_work[i].d.scale == 0.0) {
            snprintf(err, en, "read \"%s\": multiplier must not be 0", s_work[i].d.label);
            goto out;
        }
        for (uint32_t k = 0; k < i; k++)
            if (!strcmp(s_work[i].d.id, s_work[k].d.id)) {
                snprintf(err, en, "reads \"%s\" and \"%s\" would both be tag %s: give them different names",
                         s_work[k].d.label, s_work[i].d.label, s_work[i].d.id);
                goto out;
            }
    }
    uint32_t o = dlms ? from_modbus(other, s_work + n, MDCU_TAG_MAX - n)
                      : from_dlms(other, s_work + n, MDCU_TAG_MAX - n);
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t k = n; k < n + o; k++) {
            const mdcu_tag_desc_t *a = &s_work[i].d, *b = &s_work[k].d;
            uint64_t ae = (uint64_t)a->address + mdcu_tag_words(a), be = (uint64_t)b->address + mdcu_tag_words(b);
            if (s_work[i].enabled && s_work[k].enabled && a->address < be && b->address < ae) {
                snprintf(err, en, "read \"%s\": pool address %u is already used by %s read \"%s\" (%u-%u)",
                         a->label, a->address, dlms ? "Modbus" : "DLMS", b->label, b->address,
                         (unsigned)(be - 1));
                goto out;
            }
        }
    /* registers the applied PLC program writes */
    plc = load_json(MINIPLC_PLC_APPLIED);
    struct json_object *binds = get_obj(get_obj(plc, "report", json_type_object), "binds", json_type_array);
    for (uint32_t i = 0; i < n; i++) {
        if (!s_work[i].enabled) continue;
        const mdcu_tag_desc_t *a = &s_work[i].d;
        uint64_t ae = (uint64_t)a->address + mdcu_tag_words(a);
        if (ae > MDCU_PLC_TAG_BASE) {
            snprintf(err, en, "read \"%s\": pool addresses from %u are reserved for PLC tags", a->label, MDCU_PLC_TAG_BASE);
            goto out;
        }
        for (size_t k = 0; binds && k < json_object_array_length(binds); k++) {
            struct json_object *b = json_object_array_get_idx(binds, k);
            uint64_t ba = (uint64_t)get_int(b, "addr", 0), be = ba + (uint64_t)get_int(b, "words", 1);
            if (!strcmp(get_str(b, "kind", ""), "regOut") && a->address < be && ba < ae) {
                snprintf(err, en, "read \"%s\": pool address %u is written by the PLC program", a->label, a->address);
                goto out;
            }
        }
    }
    rc = 0;
out:
    pthread_mutex_unlock(&s_lock);
    if (plc) json_object_put(plc);
    if (other) json_object_put(other);
    return rc;
}

int tag_registry_check_dlms(struct json_object *doc, char *err, size_t n)
{
    return check(doc, true, err, n);
}
int tag_registry_check_modbus(struct json_object *doc, char *err, size_t n)
{
    return check(doc, false, err, n);
}

void tag_registry_keep_device(struct json_object *doc, const char *saved_path, const char *dflt)
{
    struct json_object *c = get_obj(doc, "connection", json_type_object), *j = NULL;
    if (!c || json_object_object_get_ex(c, "deviceName", &j)) return;
    char dev[TAG_DEVICE_LEN];
    struct json_object *old = saved_path && access(saved_path, R_OK) == 0 ? load_json(saved_path) : NULL;
    device_of(old, dflt, dev);
    if (old) json_object_put(old);
    json_object_object_add(c, "deviceName", json_object_new_string(dev));
}

/* ===== descriptions and edits ========================================== */

void tag_registry_description(const char *id, char *buf, size_t n)
{
    buf[0] = '\0';
    pthread_mutex_lock(&s_lock);
    for (uint32_t i = 0; i < s_n; i++)
        if (!strcmp(s_tag[i].d.id, id)) { snprintf(buf, n, "%s", s_tag[i].desc); break; }
    pthread_mutex_unlock(&s_lock);
}

struct json_object *tag_registry_edits(void)
{
    pthread_mutex_lock(&s_lock);
    struct json_object *e = edits_load();
    pthread_mutex_unlock(&s_lock);
    return e;
}

int tag_registry_patch(struct json_object *tags, char *err, size_t en)
{
    int rc = -1;
    pthread_mutex_lock(&s_lock);
    struct json_object *all = edits_load();

    json_object_object_foreach(tags, id, patch) {
        const mdcu_tag_desc_t *d = NULL;
        for (uint32_t i = 0; i < s_n && !d; i++)
            if (!strcmp(s_tag[i].d.id, id)) d = &s_tag[i].d;
        struct json_object *cur = NULL;
        bool known = json_object_object_get_ex(all, id, &cur);
        if (!patch) {                             /* reset this tag */
            json_object_object_del(all, id);
            continue;
        }
        if (!d) {
            snprintf(err, en, "no tag \"%.64s\"", id);
            goto out;
        }
        if (!json_object_is_type(patch, json_type_object)) {
            snprintf(err, en, "%s: not an object", id);
            goto out;
        }
        if (!known || !json_object_is_type(cur, json_type_object)) {
            cur = json_object_new_object();
            json_object_object_add(all, id, cur);
        }
        json_object_object_foreach(patch, key, v) {
            bool field = false;
            for (size_t i = 0; i < sizeof(k_edit) / sizeof(k_edit[0]); i++)
                field |= !strcmp(key, k_edit[i]);
            const char *bad = !field ? "is not known" : v ? edit_bad(key, v, d) : NULL;
            if (bad) {
                snprintf(err, en, "%s: %.20s %s", id, key, bad);
                goto out;
            }
            if (v) json_object_object_add(cur, key, json_object_get(v));
            else   json_object_object_del(cur, key);
        }
        if (json_object_object_length(cur) == 0) json_object_object_del(all, id);
    }
    if (json_object_object_length(all) > MAX_EDITS) {
        snprintf(err, en, "too many edited tags (max %d)", MAX_EDITS);
        goto out;
    }

    struct json_object *root = json_object_new_object();
    json_object_object_add(root, "tags", json_object_get(all));
    const char *js = json_object_to_json_string_ext(root, JSON_C_TO_STRING_PRETTY);
    if (tag_write_file(MINIPLC_TAGS_CFG, js, 0644) != 0) {
        snprintf(err, en, "cannot write tags file: %s", strerror(errno));
        rc = -2;
    } else {
        rc = 0;
        (void)rebuild_locked();
    }
    json_object_put(root);
out:
    json_object_put(all);
    pthread_mutex_unlock(&s_lock);
    return rc;
}
