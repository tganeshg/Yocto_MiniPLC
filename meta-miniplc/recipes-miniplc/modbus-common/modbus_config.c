/**
 * @file modbus_config.c
 * Parser for /etc/plc/modbus_master.json, see modbus_config.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <json-c/json.h>
#include <mdcu_regmap.h>
#include <mdcu_tag.h>

#include "modbus_config.h"

bool mb_fn_is_bit(mb_fn_t fn) { return fn == MB_FN_COIL || fn == MB_FN_DISCRETE; }

int mb_elem_regs(const mb_read_t *r)
{
    switch (r->dtype) {
    case MB_DT_U32: case MB_DT_I32: case MB_DT_F32: return 2;
    case MB_DT_U64: case MB_DT_I64: case MB_DT_F64: return 4;
    case MB_DT_STR: return r->str_len < 1 ? 1 : (r->str_len + 1) / 2;
    default:        return 1;
    }
}

int mb_tag_type(mb_dtype_t dt)
{
    static const int k[] = { MDCU_TT_BOOL, MDCU_TT_U16, MDCU_TT_I16, MDCU_TT_U32, MDCU_TT_I32,
                             MDCU_TT_U64, MDCU_TT_I64, MDCU_TT_F32, MDCU_TT_F64, MDCU_TT_STR };
    return k[dt];
}

const char *mb_fn_label(mb_fn_t fn)
{
    static const char *const k[] = { "Coil", "Discrete", "Input", "Holding" };
    return (unsigned)fn < 4 ? k[fn] : "?";
}

static int cfg_int(struct json_object *o, const char *key, int dflt)
{
    struct json_object *j = NULL;
    return json_object_object_get_ex(o, key, &j) ? json_object_get_int(j) : dflt;
}
static bool cfg_bool(struct json_object *o, const char *key, bool dflt)
{
    struct json_object *j = NULL;
    return json_object_object_get_ex(o, key, &j) ? json_object_get_boolean(j) != 0 : dflt;
}
static const char *cfg_str(struct json_object *o, const char *key, const char *dflt)
{
    struct json_object *j = NULL;
    return json_object_object_get_ex(o, key, &j) && json_object_is_type(j, json_type_string)
               ? json_object_get_string(j) : dflt;
}

static int find(const char *const *names, int n, const char *s)
{
    for (int i = 0; s && i < n; i++)
        if (!strcmp(names[i], s)) return i;
    return -1;
}
static int fn_from(const char *s)
{
    static const char *const k[] = { "coil", "discrete", "input", "holding" };
    return find(k, 4, s);
}
static int dtype_from(const char *s)
{
    static const char *const k[] = { "bool", "uint16", "int16", "uint32", "int32",
                                     "uint64", "int64", "float32", "float64", "string" };
    return s && !strcmp(s, "bit") ? MB_DT_BOOL : find(k, 10, s);
}

void mbc_parse(struct json_object *doc, mb_conn_t *conn,
               mb_read_t *reads, int max_reads, int *n_out)
{
    memset(conn, 0, sizeof(*conn));
    conn->port      = MODBUS_DEFAULT_PORT;
    conn->baud      = 9600;
    conn->parity    = 'N';
    conn->data_bits = 8;
    conn->stop_bits = 1;
    conn->poll_ms   = MODBUS_DEFAULT_POLL_MS;
    *n_out = 0;

    struct json_object *c = NULL, *arr = NULL;
    if (doc && json_object_object_get_ex(doc, "connection", &c) &&
        json_object_is_type(c, json_type_object)) {
        conn->xport = strcmp(cfg_str(c, "transport", "tcp"), "rtu") ? MB_XPORT_TCP : MB_XPORT_RTU;
        snprintf(conn->ip_address, sizeof(conn->ip_address), "%s", cfg_str(c, "ip", ""));
        conn->port = (uint16_t)cfg_int(c, "port", MODBUS_DEFAULT_PORT);
        snprintf(conn->serial_port, sizeof(conn->serial_port), "%s", cfg_str(c, "serialPort", ""));
        conn->baud = (uint32_t)cfg_int(c, "baud", 9600);
        char p = cfg_str(c, "parity", "N")[0];
        conn->parity    = p == 'E' || p == 'O' ? p : 'N';
        conn->data_bits = (uint8_t)cfg_int(c, "dataBits", 8);
        conn->stop_bits = (uint8_t)cfg_int(c, "stopBits", 1);
        int ms = cfg_int(c, "pollMs", MODBUS_DEFAULT_POLL_MS);
        conn->poll_ms   = ms < 50 ? 50 : (uint32_t)ms;
        conn->enabled   = cfg_bool(c, "enabled", false);
    }

    if (!doc || !json_object_object_get_ex(doc, "reads", &arr) ||
        !json_object_is_type(arr, json_type_array))
        return;
    size_t cnt = json_object_array_length(arr);
    int n = 0;
    for (size_t i = 0; i < cnt && n < max_reads; i++) {
        struct json_object *e = json_object_array_get_idx(arr, i);
        if (!json_object_is_type(e, json_type_object))
            continue;
        int fn = fn_from(cfg_str(e, "fn", NULL)), dt = dtype_from(cfg_str(e, "dataType", NULL));
        if (fn < 0 || dt < 0 || (mb_fn_is_bit((mb_fn_t)fn) && dt != MB_DT_BOOL))
            continue;

        mb_read_t *r = &reads[n++];
        memset(r, 0, sizeof(*r));
        snprintf(r->name, sizeof(r->name), "%s", cfg_str(e, "name", ""));
        r->enabled = cfg_bool(e, "enabled", true);
        r->unit_id = (uint8_t)cfg_int(e, "unitId", 1);
        r->fn      = (mb_fn_t)fn;
        r->address = (uint16_t)cfg_int(e, "address", 0);
        r->dtype   = (mb_dtype_t)dt;
        int sl = cfg_int(e, "length", 0);
        r->str_len = (uint16_t)(sl < 0 ? 0 : sl > MODBUS_MAX_STR_CHARS ? MODBUS_MAX_STR_CHARS : sl);
        int q   = cfg_int(e, "quantity", 1);
        int max = dt == MB_DT_STR ? 1
                : mb_fn_is_bit(r->fn) ? MODBUS_MAX_XFER_BITS
                                      : MODBUS_MAX_XFER_REGS / mb_elem_regs(r);
        r->quantity = (uint16_t)(q < 1 ? 1 : q > max ? max : q);
        const char *wo = cfg_str(e, "wordOrder", "ABCD");     /* hi/lo: old names */
        r->word_swap = !strcmp(wo, "CDAB") || !strcmp(wo, "DCBA") || !strcmp(wo, "lo");
        r->byte_swap = !strcmp(wo, "BADC") || !strcmp(wo, "DCBA");
        int bi = cfg_int(e, "bit", 0);
        r->bit_index = (uint8_t)(bi < 0 ? 0 : bi > 15 ? 15 : bi);
        struct json_object *mj = NULL;
        r->multiplier = json_object_object_get_ex(e, "multiplier", &mj) ? json_object_get_double(mj) : 1.0;
        r->pool_address = (uint16_t)cfg_int(e, "poolAddress", MDCU_RNG_R_BASE);
    }
    *n_out = n;
}

int mbc_load(const char *path, mb_conn_t *conn, mb_read_t *reads, int max_reads, int *n_out)
{
    struct json_object *doc = json_object_from_file(path ? path : MODBUS_CONFIG_FILE);
    if (doc && !json_object_is_type(doc, json_type_object)) {
        json_object_put(doc);
        doc = NULL;
    }
    mbc_parse(doc, conn, reads, max_reads, n_out);
    if (!doc) return -1;
    json_object_put(doc);
    return 0;
}

uint32_t mbc_origin(const mb_conn_t *c, const mb_read_t *r)
{
    char link[80];
    if (c->xport == MB_XPORT_RTU)
        snprintf(link, sizeof(link), "rtu|%s|%u|%c%u%u", c->serial_port, (unsigned)c->baud,
                 c->parity, c->data_bits, c->stop_bits);
    else
        snprintf(link, sizeof(link), "tcp|%s|%u", c->ip_address, c->port);
    bool reg_bit = r->dtype == MB_DT_BOOL && !mb_fn_is_bit(r->fn);
    return mdcu_tag_origin("modbus|%s|%u|%d|%u|%d%d|%d", link, r->unit_id, (int)r->fn, r->address,
                           r->word_swap, r->byte_swap, reg_bit ? r->bit_index : -1);
}
