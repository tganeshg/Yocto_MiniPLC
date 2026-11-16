/**
 * @file dlms_config.c
 * Parser for /etc/plc/dlms_master.json. Pure json-c, no Gurux -- shared by the
 * dlms-poller process and the HMI's dlms_view. See dlms_config.h for the doc
 * shape; it matches what the firmware REST handler writes.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <json-c/json.h>
#include <mdcu_regmap.h>

#include "dlms_config.h"

int dlc_dtype_words(dlc_dtype_t dt)
{
    switch (dt) {
    case DLC_DT_U16: case DLC_DT_I16:                 return 1;
    case DLC_DT_U32: case DLC_DT_I32: case DLC_DT_F32: return 2;
    case DLC_DT_U64: case DLC_DT_I64: case DLC_DT_F64: return 4;
    default:                                           return 0;
    }
}

static int json_get_int(struct json_object *o, const char *key, int dflt)
{
    struct json_object *j = NULL;
    return json_object_object_get_ex(o, key, &j) ? json_object_get_int(j) : dflt;
}

static bool json_get_bool(struct json_object *o, const char *key, bool dflt)
{
    struct json_object *j = NULL;
    return json_object_object_get_ex(o, key, &j)
               ? (json_object_get_boolean(j) ? true : false) : dflt;
}

static const char *json_get_str(struct json_object *o, const char *key, const char *dflt)
{
    struct json_object *j = NULL;
    if (json_object_object_get_ex(o, key, &j) && json_object_is_type(j, json_type_string))
        return json_object_get_string(j);
    return dflt;
}

static int dtype_from_str(const char *s, dlc_dtype_t *out)
{
    static const struct { const char *n; dlc_dtype_t t; } tbl[] = {
        {"uint16", DLC_DT_U16}, {"int16", DLC_DT_I16},
        {"uint32", DLC_DT_U32}, {"int32", DLC_DT_I32},
        {"uint64", DLC_DT_U64}, {"int64", DLC_DT_I64},
        {"float32", DLC_DT_F32}, {"float64", DLC_DT_F64},
    };
    for (size_t i = 0; s && i < sizeof(tbl) / sizeof(tbl[0]); i++)
        if (!strcmp(s, tbl[i].n)) { *out = tbl[i].t; return 0; }
    return -1;
}

/* "a.b.c.d.e.f", six numbers 0..255. */
static int obis_valid(const char *s)
{
    unsigned v[6];
    int used = 0;
    if (!s || sscanf(s, "%u.%u.%u.%u.%u.%u%n", &v[0], &v[1], &v[2], &v[3],
                     &v[4], &v[5], &used) != 6 || s[used] != '\0')
        return 0;
    for (int i = 0; i < 6; i++)
        if (v[i] > 255) return 0;
    return 1;
}

int dlc_config_load(const char *path, dlc_conn_t *conn,
                    dlc_read_t *reads, int max_reads, int *n_out)
{
    if (!conn || !reads || !n_out || max_reads < 0)
        return -1;

    int n = 0;
    memset(conn, 0, sizeof(*conn));
    conn->port           = DLC_DEFAULT_PORT;
    conn->client_address = DLC_DEFAULT_CLIENT;
    conn->server_address = DLC_DEFAULT_SERVER;
    conn->poll_ms        = DLC_DEFAULT_POLL_MS;
    *n_out = 0;

    FILE *f = fopen(path ? path : DLC_CONFIG_FILE, "r");
    if (!f)
        return 0;   /* no file: DLMS simply isn't configured */
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0 || sz > 256 * 1024) { fclose(f); return 0; }
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return 0; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    buf[rd] = 0;
    fclose(f);

    struct json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        return 0;
    }

    struct json_object *c = NULL;
    if (json_object_object_get_ex(root, "connection", &c) &&
        json_object_is_type(c, json_type_object)) {
        snprintf(conn->ip_address, sizeof(conn->ip_address), "%s", json_get_str(c, "ip", ""));
        conn->port           = (uint16_t)json_get_int(c, "port", DLC_DEFAULT_PORT);
        conn->client_address = (uint16_t)json_get_int(c, "clientAddress", DLC_DEFAULT_CLIENT);
        conn->server_address = (uint32_t)json_get_int(c, "serverAddress", DLC_DEFAULT_SERVER);
        conn->low_auth       = !strcmp(json_get_str(c, "authentication", "none"), "low");
        snprintf(conn->password, sizeof(conn->password), "%s", json_get_str(c, "password", ""));
        conn->poll_ms        = (uint32_t)json_get_int(c, "pollMs", DLC_DEFAULT_POLL_MS);
        conn->enabled        = json_get_bool(c, "enabled", false);
    }

    struct json_object *arr = NULL;
    if (json_object_object_get_ex(root, "reads", &arr) &&
        json_object_is_type(arr, json_type_array)) {
        size_t cnt = json_object_array_length(arr);
        for (size_t i = 0; i < cnt && n < max_reads; i++) {
            struct json_object *e = json_object_array_get_idx(arr, i);
            if (!json_object_is_type(e, json_type_object))
                continue;
            dlc_read_t *r = &reads[n];
            memset(r, 0, sizeof(*r));

            const char *obis = json_get_str(e, "obis", "");
            if (!obis_valid(obis) ||
                dtype_from_str(json_get_str(e, "dataType", "uint32"), &r->dtype) != 0)
                continue;
            snprintf(r->obis, sizeof(r->obis), "%s", obis);
            snprintf(r->name, sizeof(r->name), "%s", json_get_str(e, "name", obis));
            r->enabled  = json_get_bool(e, "enabled", true);
            r->obj_type = !strcmp(json_get_str(e, "objectType", "register"), "data")
                              ? DLC_OBJ_DATA : DLC_OBJ_REGISTER;
            snprintf(r->unit, sizeof(r->unit), "%s", json_get_str(e, "unit", ""));
            r->attribute = (uint8_t)json_get_int(e, "attribute", 2);
            struct json_object *mj = NULL;
            r->multiplier = json_object_object_get_ex(e, "multiplier", &mj)
                                ? json_object_get_double(mj) : 1.0;
            r->pool_address = (uint16_t)json_get_int(e, "poolAddress", MDCU_RNG_R_BASE);
            n++;
        }
    }
    json_object_put(root);
    *n_out = n;
    return 0;
}
