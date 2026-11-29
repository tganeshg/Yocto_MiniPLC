/* strptime()/timegm() are XSI/GNU extensions --- enable before any include. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "rest_api.h"
#include "rest_tags.h"
#include "rest_util.h"

#include "config/device_config.h"
#include "../core/paths.h"
#include "../core/plc_engine.h"
#include "../core/register_map.h"
#include "../core/tag_registry.h"
#include "../io/gpio_gpiod.h"
#include "../ladder/ladder_vm.h"
#include "../project/project_store.h"

#include <civetweb.h>
#include <mdcu_pool.h>
#include <mdcu_regmap.h>
#include <mdcu_tag.h>

#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static DeviceConfig *s_cfg;

static int handle_registers_get(struct mg_connection *conn, void *cbdata);
static int handle_registers_post(struct mg_connection *conn, void *cbdata);
static int handle_config_get(struct mg_connection *conn, void *cbdata);
static int handle_config_post(struct mg_connection *conn, void *cbdata);
static int handle_system_time_get(struct mg_connection *conn, void *cbdata);
static int handle_system_time_post(struct mg_connection *conn, void *cbdata);
static int handle_modbus_master(struct mg_connection *conn, void *cbdata);
static int handle_modbus_master_get(struct mg_connection *conn, void *cbdata);
static int handle_modbus_master_post(struct mg_connection *conn, void *cbdata);
static int handle_modbus_master_status(struct mg_connection *conn, void *cbdata);
static int handle_dlms_master(struct mg_connection *conn, void *cbdata);
static int handle_dlms_master_status(struct mg_connection *conn, void *cbdata);
static int handle_timezone(struct mg_connection *conn, void *cbdata);
static int handle_timezone_zones(struct mg_connection *conn, void *cbdata);
static int handle_ntp(struct mg_connection *conn, void *cbdata);
static int handle_ntp_status(struct mg_connection *conn, void *cbdata);
static int handle_ntp_sync(struct mg_connection *conn, void *cbdata);

static void send_headers_json(struct mg_connection *conn, int code)
{
    mg_printf(conn,
              "HTTP/1.1 %d OK\r\n"
              "Content-Type: application/json; charset=utf-8\r\n"
              "Connection: close\r\n"
              "Access-Control-Allow-Origin: *\r\n"
              "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
              "Access-Control-Allow-Headers: Content-Type, X-Filename\r\n"
              "\r\n",
              code);
}

static void send_empty(struct mg_connection *conn, int code)
{
    mg_printf(conn,
              "HTTP/1.1 %d OK\r\n"
              "Content-Length: 0\r\n"
              "Connection: close\r\n"
              "Access-Control-Allow-Origin: *\r\n"
              "\r\n",
              code);
}

static int handle_options(struct mg_connection *conn)
{
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (strcmp(ri->request_method, "OPTIONS") != 0)
        return 0;
    send_empty(conn, 204);
    return 204;
}

static void reply_json_obj(struct mg_connection *conn, int http_code, struct json_object *obj)
{
    const char *js = json_object_to_json_string_ext(obj, JSON_C_TO_STRING_PLAIN);
    send_headers_json(conn, http_code);
    mg_printf(conn, "%s", js);
    json_object_put(obj);
}

static void reply_json_error(struct mg_connection *conn, int http_code, const char *msg)
{
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "error", json_object_new_string(msg));
    reply_json_obj(conn, http_code, o);
}

/* Shared with the other REST files, see rest_util.h. */
int rest_options(struct mg_connection *conn) { return handle_options(conn); }
void rest_reply_json(struct mg_connection *conn, int code, struct json_object *obj)
{
    reply_json_obj(conn, code, obj);
}
void rest_reply_error(struct mg_connection *conn, int code, const char *msg)
{
    reply_json_error(conn, code, msg);
}
void rest_reply_empty(struct mg_connection *conn, int code) { send_empty(conn, code); }

struct json_object *rest_read_json(struct mg_connection *conn, long long max)
{
    long long cl = mg_get_request_info(conn)->content_length, got = 0;
    if (cl <= 0 || cl > max) {
        reply_json_error(conn, 400, "bad content length");
        return NULL;
    }
    char *buf = (char *)malloc((size_t)cl + 1);
    if (!buf) {
        reply_json_error(conn, 400, "request too large");
        return NULL;
    }
    while (got < cl) {
        int n = mg_read(conn, buf + got, (size_t)(cl - got));
        if (n <= 0) break;
        got += n;
    }
    buf[got] = 0;
    struct json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        reply_json_error(conn, 400, "invalid json");
        return NULL;
    }
    return root;
}

/* Restart the HMI so it reloads its on-disk config.
 * The shipped image is sysvinit + busybox (no systemctl), so prefer the
 * init script; fall back to systemctl for systemd-based images. Non-blocking
 * semantics: the caller has already replied by the time the HMI cycles. */
static void restart_hmi(void)
{
    if (access("/etc/init.d/miniplc-hmi", X_OK) == 0)
        (void)system("/etc/init.d/miniplc-hmi restart >/dev/null 2>&1");
    else
        (void)system("systemctl try-restart miniplc-hmi.service 2>/dev/null");
}

/* Restart an arbitrary sysvinit service (or its systemd unit) so it reloads its
 * on-disk config. `svc` must be a fixed internal name, never request input. */
static void restart_service(const char *svc)
{
    char path[128], cmd[192];
    snprintf(path, sizeof(path), "/etc/init.d/%s", svc);
    if (access(path, X_OK) == 0)
        snprintf(cmd, sizeof(cmd), "/etc/init.d/%s restart >/dev/null 2>&1", svc);
    else
        snprintf(cmd, sizeof(cmd), "systemctl try-restart %s.service 2>/dev/null", svc);
    (void)system(cmd);
}

/* Is a poller process running? The flags it left in the pool are only valid while
 * it keeps refreshing its liveness stamp (see mdcu_regmap.h). */
static int poller_alive(uint32_t stamp_reg, uint32_t max_sec)
{
    struct timespec ts;
    uint32_t seen = mdcu_get_u32(stamp_reg);
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return seen != 0 && (uint32_t)ts.tv_sec - seen <= max_sec;
}

/* connection.enabled of a saved settings file. */
static int config_enabled(const char *path)
{
    struct json_object *doc = json_object_from_file(path), *c = NULL, *en = NULL;
    int on = doc && json_object_object_get_ex(doc, "connection", &c) &&
             json_object_is_type(c, json_type_object) &&
             json_object_object_get_ex(c, "enabled", &en) && json_object_get_boolean(en);
    if (doc) json_object_put(doc);
    return on;
}

static int miniplc_save_post_body(struct mg_connection *conn, const char *path)
{
    const struct mg_request_info *ri = mg_get_request_info(conn);
    long long cl = ri->content_length;
    if (cl < 0 || cl > 32 * 1024 * 1024)
        return -EINVAL;

    FILE *out = fopen(path, "wb");
    if (!out)
        return -errno;

    long long left = cl;
    char buf[8192];
    while (left > 0) {
        size_t chunk = (size_t)(left > (long long)sizeof(buf) ? sizeof(buf) : left);
        int n = mg_read(conn, buf, chunk);
        if (n <= 0)
            break;
        if (fwrite(buf, 1, (size_t)n, out) != (size_t)n) {
            fclose(out);
            unlink(path);
            return -EIO;
        }
        left -= n;
    }
    fclose(out);
    return 0;
}

static void parse_query_regs(const char *qs, char *type, size_t type_sz, uint16_t *start, uint16_t *count)
{
    strncpy(type, "holding", type_sz - 1);
    type[type_sz - 1] = 0;
    *start = 0;
    *count = 16;

    if (!qs || !*qs)
        return;

    char buf[384];
    strncpy(buf, qs, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;

    char *save = NULL;
    for (char *p = strtok_r(buf, "&", &save); p; p = strtok_r(NULL, "&", &save)) {
        char *eq = strchr(p, '=');
        if (!eq)
            continue;
        *eq++ = 0;
        if (!strcmp(p, "type"))
            snprintf(type, type_sz, "%s", eq);
        else if (!strcmp(p, "start"))
            *start = (uint16_t)strtoul(eq, NULL, 10);
        else if (!strcmp(p, "count"))
            *count = (uint16_t)strtoul(eq, NULL, 10);
    }
}

static int handle_status(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (strcmp(ri->request_method, "GET") != 0) {
        reply_json_error(conn, 405, "method not allowed");
        return 405;
    }

    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "plc_run", json_object_new_boolean(plc_engine_logic_is_running()));
    json_object_object_add(o, "logic_run", json_object_new_boolean(plc_engine_logic_is_running()));
    json_object_object_add(o, "program_loaded", json_object_new_boolean(ladder_vm_program_loaded()));
    json_object_object_add(o, "scan_ms", json_object_new_int((int32_t)plc_engine_get_scan_ms()));
    json_object_object_add(o, "cycle_ns_last", json_object_new_int64((int64_t)plc_engine_last_cycle_ns()));
    json_object_object_add(o, "cycle_ns_avg", json_object_new_int64((int64_t)plc_engine_avg_cycle_ns()));
    json_object_object_add(o, "overruns", json_object_new_int64((int64_t)plc_engine_overrun_count()));
    json_object_object_add(o, "gpio_ok", json_object_new_boolean(gpio_gpiod_available()));
    json_object_object_add(o, "fw_version", json_object_new_string(MINIPLC_FW_VERSION));
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_program_start(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    plc_engine_logic_start();
    send_empty(conn, 204);
    return 204;
}

static int handle_program_stop(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    plc_engine_logic_stop();
    send_empty(conn, 204);
    return 204;
}

static int handle_registers(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (!strcmp(ri->request_method, "GET"))
        return handle_registers_get(conn, cbdata);
    if (!strcmp(ri->request_method, "POST"))
        return handle_registers_post(conn, cbdata);
    reply_json_error(conn, 405, "method not allowed");
    return 405;
}

static int handle_registers_get(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    const struct mg_request_info *ri = mg_get_request_info(conn);

    char type[32];
    uint16_t start, count;
    parse_query_regs(ri->query_string, type, sizeof(type), &start, &count);
    if (count == 0 || count > 512)
        count = 16;

    struct json_object *arr = json_object_new_array();
    if (!strcmp(type, "coil") || !strcmp(type, "coils")) {
        uint8_t tmp[512];
        reg_map_read_coils_block(start, count, tmp);
        for (uint16_t i = 0; i < count; i++)
            json_object_array_add(arr, json_object_new_int(tmp[i]));
    } else if (!strcmp(type, "discrete") || !strcmp(type, "discrete_input")) {
        uint8_t tmp[512];
        reg_map_read_discrete_block(start, count, tmp);
        for (uint16_t i = 0; i < count; i++)
            json_object_array_add(arr, json_object_new_int(tmp[i]));
    } else if (!strcmp(type, "holding")) {
        uint16_t tmp[512];
        reg_map_read_holding_block(start, count, tmp);
        for (uint16_t i = 0; i < count; i++)
            json_object_array_add(arr, json_object_new_int(tmp[i]));
    } else if (!strcmp(type, "input_register") || !strcmp(type, "input")) {
        uint16_t tmp[512];
        reg_map_read_input_reg_block(start, count, tmp);
        for (uint16_t i = 0; i < count; i++)
            json_object_array_add(arr, json_object_new_int(tmp[i]));
    }

    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "type", json_object_new_string(type));
    json_object_object_add(o, "start", json_object_new_int(start));
    json_object_object_add(o, "values", arr);
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_registers_post(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    const struct mg_request_info *ri = mg_get_request_info(conn);

    long long cl = ri->content_length;
    if (cl <= 0 || cl > 65536) {
        reply_json_error(conn, 400, "bad content length");
        return 400;
    }

    char *buf = (char *)malloc((size_t)cl + 1);
    if (!buf) {
        reply_json_error(conn, 500, "alloc");
        return 500;
    }

    long long got = 0;
    while (got < cl) {
        int n = mg_read(conn, buf + got, (size_t)(cl - got));
        if (n <= 0)
            break;
        got += n;
    }
    buf[got] = 0;

    json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root) {
        reply_json_error(conn, 400, "invalid json");
        return 400;
    }

    json_object *hold = NULL;
    json_object *coils = NULL;
    if (json_object_object_get_ex(root, "holding", &hold) && json_object_is_type(hold, json_type_array)) {
        int n = json_object_array_length(hold);
        uint16_t tmp[512];
        uint16_t m = (uint16_t)(n > 512 ? 512 : n);
        for (uint16_t i = 0; i < m; i++) {
            json_object *el = json_object_array_get_idx(hold, i);
            tmp[i] = (uint16_t)json_object_get_int(el);
        }
        reg_map_write_holding_block(0, tmp, m);
    }
    if (json_object_object_get_ex(root, "coils", &coils) && json_object_is_type(coils, json_type_array)) {
        int n = json_object_array_length(coils);
        uint8_t tmp[512];
        uint16_t m = (uint16_t)(n > 512 ? 512 : n);
        for (uint16_t i = 0; i < m; i++) {
            json_object *el = json_object_array_get_idx(coils, i);
            tmp[i] = json_object_get_int(el) ? 1u : 0u;
        }
        reg_map_write_coils_block(0, tmp, m);
    }

    json_object_put(root);
    send_empty(conn, 204);
    return 204;
}

static int handle_io_get(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    if (strcmp(mg_get_request_info(conn)->request_method, "GET") != 0) {
        reply_json_error(conn, 405, "method not allowed");
        return 405;
    }

    struct json_object *di = json_object_new_array();
    struct json_object *co = json_object_new_array();
    for (int i = 0; i < 4; i++) {
        json_object_array_add(di, json_object_new_int(reg_get_discrete_input((uint16_t)i)));
        json_object_array_add(co, json_object_new_int(reg_get_coil((uint16_t)i)));
    }
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "di", di);
    json_object_object_add(o, "do", co);
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_io_do_post(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    long long cl = mg_get_request_info(conn)->content_length;
    if (cl <= 0 || cl > 4096) {
        reply_json_error(conn, 400, "bad body");
        return 400;
    }
    char *buf = (char *)malloc((size_t)cl + 1);
    if (!buf)
        return 500;
    long long got = 0;
    while (got < cl) {
        int n = mg_read(conn, buf + got, (size_t)(cl - got));
        if (n <= 0)
            break;
        got += n;
    }
    buf[got] = 0;
    json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root) {
        reply_json_error(conn, 400, "invalid json");
        return 400;
    }
    json_object *idxo = NULL;
    json_object *valo = NULL;
    if (json_object_object_get_ex(root, "index", &idxo) && json_object_object_get_ex(root, "value", &valo)) {
        int idx = json_object_get_int(idxo);
        int val = json_object_get_int(valo);
        if (idx >= 0 && idx < 4)
            reg_set_coil((uint16_t)idx, val ? 1u : 0u);
    }
    json_object_put(root);
    send_empty(conn, 204);
    return 204;
}

static int handle_project_upload(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    if (strcmp(mg_get_request_info(conn)->request_method, "POST") != 0) {
        reply_json_error(conn, 405, "method not allowed");
        return 405;
    }

    if (miniplc_save_post_body(conn, MINIPLC_UPLOAD_ZIP) != 0) {
        reply_json_error(conn, 400, "upload failed");
        return 400;
    }
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "ok", json_object_new_boolean(1));
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_project_apply(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    int r = project_store_apply_zip();
    if (r != 0) {
        reply_json_error(conn, 400, "apply failed");
        return 400;
    }
    plc_engine_logic_start();
    restart_hmi();
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "ok", json_object_new_boolean(1));
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_config(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (!strcmp(ri->request_method, "GET"))
        return handle_config_get(conn, cbdata);
    if (!strcmp(ri->request_method, "POST"))
        return handle_config_post(conn, cbdata);
    reply_json_error(conn, 405, "method not allowed");
    return 405;
}

/* ---- Modbus master (JSON poll-list config) -------------------------------
 * The Modbus TCP master runs in the HMI process, not here. These handlers
 * own the on-disk config the HMI reads on start; the live status is published
 * by the HMI into reserved SYS pool slots (see MDCU_SYS_MBM_* in
 * mdcu_regmap.h). The config document is:
 *   { "connection": { "enabled":bool, "transport":"tcp|rtu", "pollMs":int,
 *                     tcp:  "ip":str, "port":int,
 *                     rtu:  "serialPort":str(/dev/tty*), "baud":int,
 *                           "parity":"N|E|O", "dataBits":7|8, "stopBits":1|2 },
 *     "reads": [ { "id":str, "name":str, "enabled":bool, "unitId":int,
 *                  "fn":"coil|discrete|input|holding", "address":int,
 *                  "dataType":"bool|uint16|int16|uint32|int32|uint64|int64|
 *                              float32|float64|string",
 *                  "quantity":int, "wordOrder":"ABCD|DCBA|CDAB|BADC",
 *                  "bit":int(0-15, bool on a register table),
 *                  "length":int(chars, string only),
 *                  "enum":str("0:Off;1:Run;2:Fault", display-only),
 *                  "multiplier":double, "poolAddress":int }, ... ] }
 * POST validates the whole document, rewrites the file, and restarts
 * modbus-poller so that it loads it. */
#define MBM_DEF_PORT    502
#define MBM_DEF_POLLMS  1000
#define MBM_MAX_READS   64

/* Accept only characters valid in a dotted IPv4 or a short hostname. The poller's
 * ip field is char[16], so cap at 15. */
static int mbm_host_ok(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n == 0 || n > 15)
        return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') || c == '.' || c == '-'))
            return 0;
    }
    return 1;
}

/* Function code family: 1 = bit table (coil/discrete), 0 = register table
 * (input/holding), -1 = unknown. */
static int mbm_fn_is_bit(const char *fn)
{
    if (!fn) return -1;
    if (!strcmp(fn, "coil") || !strcmp(fn, "discrete")) return 1;
    if (!strcmp(fn, "input") || !strcmp(fn, "holding")) return 0;
    return -1;
}

/* Registers consumed by one element of a fixed-width data type. Returns:
 *   >0  fixed width (1/2/4 registers),
 *    0  variable width ("string" — resolved from the length field),
 *   -1  unknown type. */
static int mbm_dtype_regs(const char *dt)
{
    if (!dt) return -1;
    if (!strcmp(dt, "bool") || !strcmp(dt, "bit"))                        return 1;
    if (!strcmp(dt, "uint16") || !strcmp(dt, "int16"))                    return 1;
    if (!strcmp(dt, "uint32") || !strcmp(dt, "int32") || !strcmp(dt, "float32")) return 2;
    if (!strcmp(dt, "uint64") || !strcmp(dt, "int64") || !strcmp(dt, "float64")) return 4;
    if (!strcmp(dt, "string")) return 0;
    return -1;
}

/* bool/bit data type (a single boolean, from a bit table or a register bit). */
static int mbm_dtype_is_bit(const char *dt)
{
    return dt && (!strcmp(dt, "bool") || !strcmp(dt, "bit"));
}

static int mbm_dtype_is_string(const char *dt)
{
    return dt && !strcmp(dt, "string");
}

/* Accept the four byte/word orderings, plus legacy hi/lo aliases. */
static int mbm_wordorder_ok(const char *wo)
{
    return wo && (!strcmp(wo, "ABCD") || !strcmp(wo, "DCBA") ||
                  !strcmp(wo, "CDAB") || !strcmp(wo, "BADC") ||
                  !strcmp(wo, "hi")   || !strcmp(wo, "lo"));
}

static int mbm_str_field(struct json_object *o, const char *key, const char **out)
{
    struct json_object *j = NULL;
    if (json_object_object_get_ex(o, key, &j) && json_object_is_type(j, json_type_string)) {
        *out = json_object_get_string(j);
        return 1;
    }
    return 0;
}

/* Validate one read entry. Returns 1 on success, 0 on failure with *err set to
 * a static message. */
static int mbm_read_ok(struct json_object *e, const char **err)
{
    const char *fn = NULL, *dt = NULL, *wo = NULL;
    struct json_object *j = NULL;

    if (!json_object_is_type(e, json_type_object)) { *err = "read entry not an object"; return 0; }

    if (!mbm_str_field(e, "fn", &fn)) { *err = "read.fn missing"; return 0; }
    int bitfam = mbm_fn_is_bit(fn);
    if (bitfam < 0) { *err = "read.fn invalid"; return 0; }

    if (!mbm_str_field(e, "dataType", &dt)) { *err = "read.dataType missing"; return 0; }
    int elem_regs = mbm_dtype_regs(dt);
    if (elem_regs < 0) { *err = "read.dataType invalid"; return 0; }

    int dt_is_bit = mbm_dtype_is_bit(dt);
    int dt_is_str = mbm_dtype_is_string(dt);

    /* fn/dataType consistency: coil/discrete tables carry only bool; register
     * tables carry any type (bool = extract one bit from a register). */
    if (bitfam && !dt_is_bit) { *err = "coil/discrete function needs bool dataType"; return 0; }

    /* wordOrder is optional; if present it must be one of the four orderings. */
    if (mbm_str_field(e, "wordOrder", &wo) && !mbm_wordorder_ok(wo)) {
        *err = "read.wordOrder invalid (ABCD|DCBA|CDAB|BADC)"; return 0;
    }

    int unit = 1, addr = 0, qty = 1, pool = 0, bit = 0, length = 0;
    if (json_object_object_get_ex(e, "unitId", &j))      unit   = json_object_get_int(j);
    if (json_object_object_get_ex(e, "address", &j))     addr   = json_object_get_int(j);
    if (json_object_object_get_ex(e, "quantity", &j))    qty    = json_object_get_int(j);
    if (json_object_object_get_ex(e, "poolAddress", &j)) pool   = json_object_get_int(j);
    if (json_object_object_get_ex(e, "bit", &j))         bit    = json_object_get_int(j);
    if (json_object_object_get_ex(e, "length", &j))      length = json_object_get_int(j);

    if (unit < 0 || unit > 247)   { *err = "read.unitId out of range (0-247)"; return 0; }
    if (addr < 0 || addr > 65535) { *err = "read.address out of range (0-65535)"; return 0; }
    if (qty < 1)                  { *err = "read.quantity must be >= 1"; return 0; }

    /* bit index only applies to bool on a register table. */
    if (!bitfam && dt_is_bit && (bit < 0 || bit > 15)) {
        *err = "read.bit out of range (0-15)"; return 0;
    }

    /* Compute the Modbus transfer size and the pool footprint. */
    long regs_read, pool_words;
    if (bitfam) {
        /* coil/discrete: qty bits, each stored as one pool word. */
        if (qty > 2000) { *err = "read.quantity exceeds 2000 bits"; return 0; }
        regs_read  = 0;
        pool_words = qty;
    } else if (dt_is_str) {
        /* string: one fixed-length string (quantity is ignored). */
        if (length < 1 || length > 250) { *err = "read.length out of range (1-250 chars)"; return 0; }
        regs_read  = (length + 1) / 2;
        pool_words = regs_read;
    } else if (dt_is_bit) {
        /* bool on a register table: read qty registers, extract one bit each. */
        regs_read  = qty;
        pool_words = qty;
    } else {
        regs_read  = (long)qty * elem_regs;
        pool_words = regs_read;
    }

    if (!bitfam && regs_read > 125) { *err = "read transfer exceeds 125 registers"; return 0; }

    /* Pool footprint must fit inside the R (general/shared) range where
     * protocol pollers live: [6000, 49999]. S and I are off-limits. */
    long base = (long)MDCU_RNG_R_BASE;
    long end  = base + (long)MDCU_RNG_R_LEN - 1;
    if (pool < base || pool + pool_words - 1 > end) { *err = "read.poolAddress footprint out of R (general) range"; return 0; }

    return 1;
}

/* Standard Modbus RTU baud rates. */
static int mbm_baud_ok(int b)
{
    switch (b) {
        case 1200: case 2400: case 4800: case 9600:
        case 19200: case 38400: case 57600: case 115200: return 1;
    }
    return 0;
}

/* Serial device path: must be a /dev/... node, conservative char set, <=31. */
static int mbm_serial_ok(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n < 6 || n > 31)          return 0;
    if (strncmp(s, "/dev/", 5))   return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') || c == '/' || c == '.' ||
              c == '-' || c == '_'))
            return 0;
    }
    return 1;
}

/* Validate the connection block. transport ∈ {tcp, rtu}; tcp needs ip/port,
 * rtu needs serialPort/baud/parity/dataBits/stopBits. Returns 1 on success,
 * 0 with *err set on failure. */
static int mbm_conn_ok(struct json_object *c, const char **err)
{
    struct json_object *j = NULL;
    const char *transport = "tcp";
    (void)mbm_str_field(c, "transport", &transport);

    int pollMs = MBM_DEF_POLLMS;
    if (json_object_object_get_ex(c, "pollMs", &j)) pollMs = json_object_get_int(j);
    if (pollMs < 50 || pollMs > 3600000) { *err = "connection.pollMs out of range (50-3600000)"; return 0; }

    if (!strcmp(transport, "tcp")) {
        const char *ip = "";
        int port = MBM_DEF_PORT;
        (void)mbm_str_field(c, "ip", &ip);
        if (json_object_object_get_ex(c, "port", &j)) port = json_object_get_int(j);
        if (!mbm_host_ok(ip))         { *err = "connection.ip invalid"; return 0; }
        if (port < 1 || port > 65535) { *err = "connection.port out of range (1-65535)"; return 0; }
    } else if (!strcmp(transport, "rtu")) {
        const char *sp = "", *parity = "N";
        int baud = 9600, dataBits = 8, stopBits = 1;
        (void)mbm_str_field(c, "serialPort", &sp);
        (void)mbm_str_field(c, "parity", &parity);
        if (json_object_object_get_ex(c, "baud", &j))     baud     = json_object_get_int(j);
        if (json_object_object_get_ex(c, "dataBits", &j)) dataBits = json_object_get_int(j);
        if (json_object_object_get_ex(c, "stopBits", &j)) stopBits = json_object_get_int(j);
        if (!mbm_serial_ok(sp)) { *err = "connection.serialPort invalid (/dev/tty*)"; return 0; }
        if (!mbm_baud_ok(baud)) { *err = "connection.baud invalid"; return 0; }
        if (strcmp(parity, "N") && strcmp(parity, "E") && strcmp(parity, "O")) {
            *err = "connection.parity invalid (N|E|O)"; return 0;
        }
        if (dataBits != 7 && dataBits != 8) { *err = "connection.dataBits invalid (7|8)"; return 0; }
        if (stopBits != 1 && stopBits != 2) { *err = "connection.stopBits invalid (1|2)"; return 0; }
    } else {
        *err = "connection.transport invalid (tcp|rtu)"; return 0;
    }
    return 1;
}

/* Build a sane default config document (disabled, TCP, no reads). */
static struct json_object *mbm_default_doc(void)
{
    struct json_object *root = json_object_new_object();
    struct json_object *conn = json_object_new_object();
    json_object_object_add(conn, "enabled",   json_object_new_boolean(0));
    json_object_object_add(conn, "transport", json_object_new_string("tcp"));
    json_object_object_add(conn, "ip",        json_object_new_string(""));
    json_object_object_add(conn, "port",      json_object_new_int(MBM_DEF_PORT));
    json_object_object_add(conn, "pollMs",    json_object_new_int(MBM_DEF_POLLMS));
    json_object_object_add(root, "connection", conn);
    json_object_object_add(root, "reads", json_object_new_array());
    return root;
}

static int handle_modbus_master_get(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    struct json_object *root = NULL;

    /* Echo the on-disk document back if it parses; otherwise a default. */
    FILE *f = fopen(MINIPLC_MODBUS_MASTER_CFG, "r");
    if (f) {
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        if (sz > 0 && sz < 512 * 1024) {
            fseek(f, 0, SEEK_SET);
            char *buf = (char *)malloc((size_t)sz + 1);
            if (buf) {
                size_t rd = fread(buf, 1, (size_t)sz, f);
                buf[rd] = 0;
                root = json_tokener_parse(buf);
                free(buf);
            }
        }
        fclose(f);
    }
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        root = mbm_default_doc();
    }
    tag_registry_keep_device(root, NULL, TAG_MODBUS_DEVICE);
    reply_json_obj(conn, 200, root);
    return 200;
}

static int handle_modbus_master_post(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    long long cl = mg_get_request_info(conn)->content_length;
    if (cl <= 0 || cl > 512 * 1024) {
        reply_json_error(conn, 400, "bad content length");
        return 400;
    }
    char *buf = (char *)malloc((size_t)cl + 1);
    if (!buf) {
        reply_json_error(conn, 500, "alloc");
        return 500;
    }
    long long got = 0;
    while (got < cl) {
        int n = mg_read(conn, buf + got, (size_t)(cl - got));
        if (n <= 0)
            break;
        got += n;
    }
    buf[got] = 0;
    struct json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        reply_json_error(conn, 400, "invalid json");
        return 400;
    }

    /* ---- connection block ---- */
    struct json_object *conn_o = NULL;
    if (!json_object_object_get_ex(root, "connection", &conn_o) ||
        !json_object_is_type(conn_o, json_type_object)) {
        json_object_put(root);
        reply_json_error(conn, 400, "missing connection block");
        return 400;
    }
    const char *cerr = "invalid connection values";
    if (!mbm_conn_ok(conn_o, &cerr)) {
        json_object_put(root);
        reply_json_error(conn, 400, cerr);
        return 400;
    }

    /* ---- reads array ---- */
    struct json_object *reads = NULL;
    if (!json_object_object_get_ex(root, "reads", &reads) ||
        !json_object_is_type(reads, json_type_array)) {
        json_object_put(root);
        reply_json_error(conn, 400, "missing reads array");
        return 400;
    }
    size_t nreads = json_object_array_length(reads);
    if (nreads > MBM_MAX_READS) {
        json_object_put(root);
        reply_json_error(conn, 400, "too many read entries");
        return 400;
    }
    for (size_t i = 0; i < nreads; i++) {
        const char *err = "invalid read entry";
        if (!mbm_read_ok(json_object_array_get_idx(reads, i), &err)) {
            json_object_put(root);
            reply_json_error(conn, 400, err);
            return 400;
        }
    }

    char terr[200];
    tag_registry_keep_device(root, MINIPLC_MODBUS_MASTER_CFG, TAG_MODBUS_DEVICE);
    if (tag_registry_check_modbus(root, terr, sizeof(terr)) != 0) {
        json_object_put(root);
        reply_json_error(conn, 400, terr);
        return 400;
    }

    /* Persist the normalized document. */
    if (tag_write_file(MINIPLC_MODBUS_MASTER_CFG,
                       json_object_to_json_string_ext(root, JSON_C_TO_STRING_PRETTY), 0644) != 0) {
        json_object_put(root);
        reply_json_error(conn, 500, "cannot write config");
        return 500;
    }
    (void)tag_registry_rebuild();
    json_object_put(root);

    /* Apply: restart the poller so that it loads the new file. */
    restart_service("modbus-poller");

    send_empty(conn, 204);
    return 204;
}

static int handle_modbus_master(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (!strcmp(ri->request_method, "GET"))
        return handle_modbus_master_get(conn, cbdata);
    if (!strcmp(ri->request_method, "POST"))
        return handle_modbus_master_post(conn, cbdata);
    reply_json_error(conn, 405, "method not allowed");
    return 405;
}

static int handle_modbus_master_status(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (strcmp(ri->request_method, "GET") != 0) {
        reply_json_error(conn, 405, "method not allowed");
        return 405;
    }

    uint16_t flags = 0;
    uint32_t errs = 0, ok = 0, last = 0;
    int alive = 0;
    if (mdcu_pool_is_open()) {
        alive = poller_alive(MDCU_SYS_MBM_ALIVE_SEC, MDCU_SYS_MBM_ALIVE_MAX_SEC);
        flags = mdcu_get_u16(MDCU_SYS_MBM_FLAGS);
        errs  = mdcu_get_u32(MDCU_SYS_MBM_ERRORS);
        ok    = mdcu_get_u32(MDCU_SYS_MBM_SUCCESS);
        last  = mdcu_get_u32(MDCU_SYS_MBM_LASTUPD_SEC);
    }

    /* A poller that isn't running can't vouch for its flags; then the saved
     * config says what should be. */
    int enabled = alive ? (flags & MDCU_SYS_MBM_FLAG_ENABLED) != 0
                        : config_enabled(MINIPLC_MODBUS_MASTER_CFG);
    json_object *o = json_object_new_object();
    json_object_object_add(o, "connected",     json_object_new_boolean(alive && (flags & MDCU_SYS_MBM_FLAG_CONNECTED) != 0));
    json_object_object_add(o, "pollerRunning", json_object_new_boolean(alive));
    json_object_object_add(o, "enabled",       json_object_new_boolean(enabled));
    json_object_object_add(o, "errorCount",    json_object_new_int64((int64_t)errs));
    json_object_object_add(o, "successCount",  json_object_new_int64((int64_t)ok));
    json_object_object_add(o, "lastUpdateSec", json_object_new_int64((int64_t)last));
    reply_json_obj(conn, 200, o);
    return 200;
}

/* ===== DLMS/COSEM master (client) config ============================== */
/*
 * Same split as the Modbus master: this process (firmware) owns the JSON
 * document and validates it; the dlms-poller process reads the file on start
 * (dlms_config.c), polls the meter and publishes live counters into the SYS
 * pool slots MDCU_SYS_DLM_*, which the status endpoint serves.
 *
 * GET never returns the LOW-auth password (only "passwordSet"). On POST an
 * empty/missing password keeps the stored one, so the UI can save other
 * changes without re-typing it.
 */
#define DLM_DEF_PORT    4059
#define DLM_DEF_POLLMS  2000
#define DLM_MAX_READS   32

static int dlm_obis_ok(const char *s)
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

/* Pool footprint of a dataType in 16-bit registers, 0 if unknown. */
static int dlm_dtype_words(const char *dt)
{
    if (!dt) return 0;
    if (!strcmp(dt, "uint16") || !strcmp(dt, "int16")) return 1;
    if (!strcmp(dt, "uint32") || !strcmp(dt, "int32") || !strcmp(dt, "float32")) return 2;
    if (!strcmp(dt, "uint64") || !strcmp(dt, "int64") || !strcmp(dt, "float64")) return 4;
    return 0;
}

/* Printable ASCII only, 0 < len <= maxlen (or len == 0 when allow_empty). */
static int dlm_text_ok(const char *s, size_t maxlen, int allow_empty)
{
    size_t n = s ? strlen(s) : 0;
    if (n > maxlen || (n == 0 && !allow_empty)) return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] > 0x7E) return 0;
    return 1;
}

/* Load the on-disk document (or NULL if absent/invalid). Caller json_object_put()s. */
static struct json_object *dlm_load_doc(void)
{
    struct json_object *root = NULL;
    FILE *f = fopen(MINIPLC_DLMS_MASTER_CFG, "r");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz > 0 && sz < 256 * 1024) {
        fseek(f, 0, SEEK_SET);
        char *buf = (char *)malloc((size_t)sz + 1);
        if (buf) {
            size_t rd = fread(buf, 1, (size_t)sz, f);
            buf[rd] = 0;
            root = json_tokener_parse(buf);
            free(buf);
        }
    }
    fclose(f);
    if (root && !json_object_is_type(root, json_type_object)) {
        json_object_put(root);
        root = NULL;
    }
    return root;
}

static struct json_object *dlm_default_doc(void)
{
    struct json_object *root = json_object_new_object();
    struct json_object *c = json_object_new_object();
    json_object_object_add(c, "enabled",       json_object_new_boolean(0));
    json_object_object_add(c, "ip",            json_object_new_string(""));
    json_object_object_add(c, "port",          json_object_new_int(DLM_DEF_PORT));
    json_object_object_add(c, "clientAddress", json_object_new_int(16));
    json_object_object_add(c, "serverAddress", json_object_new_int(1));
    json_object_object_add(c, "authentication", json_object_new_string("none"));
    json_object_object_add(c, "pollMs",        json_object_new_int(DLM_DEF_POLLMS));
    json_object_object_add(root, "connection", c);
    json_object_object_add(root, "reads", json_object_new_array());
    return root;
}

static int handle_dlms_master_get(struct mg_connection *conn)
{
    struct json_object *root = dlm_load_doc();
    if (!root) root = dlm_default_doc();
    tag_registry_keep_device(root, NULL, TAG_DLMS_DEVICE);

    /* Never leak the password; tell the UI whether one is stored. */
    struct json_object *c = NULL;
    if (json_object_object_get_ex(root, "connection", &c) &&
        json_object_is_type(c, json_type_object)) {
        struct json_object *pw = NULL;
        int set = json_object_object_get_ex(c, "password", &pw) &&
                  json_object_is_type(pw, json_type_string) &&
                  json_object_get_string_len(pw) > 0;
        json_object_object_del(c, "password");
        json_object_object_add(c, "passwordSet", json_object_new_boolean(set));
    }
    reply_json_obj(conn, 200, root);
    return 200;
}

/* Validate + normalise one read into a fresh object (only known keys).
 * Returns NULL with *err set on failure. */
static struct json_object *dlm_read_norm(struct json_object *e, const char **err)
{
    struct json_object *j = NULL;
    const char *name = "", *obis = NULL, *otype = "register", *dt = NULL, *unit = "";

    if (!json_object_is_type(e, json_type_object)) { *err = "read entry not an object"; return NULL; }
    (void)mbm_str_field(e, "name", &name);
    (void)mbm_str_field(e, "objectType", &otype);
    (void)mbm_str_field(e, "unit", &unit);
    if (!mbm_str_field(e, "obis", &obis) || !dlm_obis_ok(obis)) { *err = "read.obis invalid (expect a.b.c.d.e.f, each 0-255)"; return NULL; }
    if (!mbm_str_field(e, "dataType", &dt) || dlm_dtype_words(dt) == 0) { *err = "read.dataType invalid (uint16|int16|uint32|int32|uint64|int64|float32|float64)"; return NULL; }
    if (strcmp(otype, "register") && strcmp(otype, "data")) { *err = "read.objectType invalid (register|data)"; return NULL; }
    if (!dlm_text_ok(name, 39, 1)) { *err = "read.name invalid (printable ASCII, max 39 chars)"; return NULL; }
    if (!dlm_text_ok(unit, 7, 1))  { *err = "read.unit invalid (printable ASCII, max 7 chars)"; return NULL; }

    int attr = 2, pool = 0, enabled = 1;
    double mult = 1.0;
    if (json_object_object_get_ex(e, "attribute", &j))   attr = json_object_get_int(j);
    if (json_object_object_get_ex(e, "poolAddress", &j)) pool = json_object_get_int(j);
    if (json_object_object_get_ex(e, "enabled", &j))     enabled = json_object_get_boolean(j) ? 1 : 0;
    if (json_object_object_get_ex(e, "multiplier", &j))  mult = json_object_get_double(j);
    if (attr < 1 || attr > 20) { *err = "read.attribute out of range (1-20)"; return NULL; }
    if (!(mult == mult) || mult > 1e12 || mult < -1e12) { *err = "read.multiplier invalid"; return NULL; }

    long words = dlm_dtype_words(dt);
    long base = (long)MDCU_RNG_R_BASE, end = base + (long)MDCU_RNG_R_LEN - 1;
    if (pool < base || pool + words - 1 > end) { *err = "read.poolAddress footprint out of R (general) range"; return NULL; }

    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "name",        json_object_new_string(name));
    json_object_object_add(o, "enabled",     json_object_new_boolean(enabled));
    json_object_object_add(o, "obis",        json_object_new_string(obis));
    json_object_object_add(o, "objectType",  json_object_new_string(otype));
    json_object_object_add(o, "attribute",   json_object_new_int(attr));
    json_object_object_add(o, "dataType",    json_object_new_string(dt));
    json_object_object_add(o, "multiplier",  json_object_new_double(mult));
    json_object_object_add(o, "unit",        json_object_new_string(unit));
    json_object_object_add(o, "poolAddress", json_object_new_int(pool));
    return o;
}

static int handle_dlms_master_post(struct mg_connection *conn)
{
    long long cl = mg_get_request_info(conn)->content_length;
    if (cl <= 0 || cl > 256 * 1024) { reply_json_error(conn, 400, "bad content length"); return 400; }
    char *buf = (char *)malloc((size_t)cl + 1);
    if (!buf) { reply_json_error(conn, 500, "alloc"); return 500; }
    long long got = 0;
    while (got < cl) {
        int n = mg_read(conn, buf + got, (size_t)(cl - got));
        if (n <= 0) break;
        got += n;
    }
    buf[got] = 0;
    struct json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        reply_json_error(conn, 400, "invalid json");
        return 400;
    }

#define DLM_FAIL(msg) do { json_object_put(root); reply_json_error(conn, 400, (msg)); return 400; } while (0)

    /* ---- connection ---- */
    struct json_object *c = NULL, *j = NULL;
    if (!json_object_object_get_ex(root, "connection", &c) ||
        !json_object_is_type(c, json_type_object))
        DLM_FAIL("missing connection block");

    const char *ip = "", *auth = "none", *pw = "";
    (void)mbm_str_field(c, "ip", &ip);
    (void)mbm_str_field(c, "authentication", &auth);
    (void)mbm_str_field(c, "password", &pw);
    int port = DLM_DEF_PORT, client = 16, server = 1, pollMs = DLM_DEF_POLLMS, enabled = 0;
    if (json_object_object_get_ex(c, "port", &j))          port   = json_object_get_int(j);
    if (json_object_object_get_ex(c, "clientAddress", &j)) client = json_object_get_int(j);
    if (json_object_object_get_ex(c, "serverAddress", &j)) server = json_object_get_int(j);
    if (json_object_object_get_ex(c, "pollMs", &j))        pollMs = json_object_get_int(j);
    if (json_object_object_get_ex(c, "enabled", &j))       enabled = json_object_get_boolean(j) ? 1 : 0;

    if (!mbm_host_ok(ip))                    DLM_FAIL("connection.ip invalid");
    if (port < 1 || port > 65535)            DLM_FAIL("connection.port out of range (1-65535)");
    if (client < 1 || client > 65535)        DLM_FAIL("connection.clientAddress out of range (1-65535)");
    if (server < 1 || server > 65535)        DLM_FAIL("connection.serverAddress out of range (1-65535)");
    if (pollMs < 200 || pollMs > 3600000)    DLM_FAIL("connection.pollMs out of range (200-3600000)");
    if (strcmp(auth, "none") && strcmp(auth, "low")) DLM_FAIL("connection.authentication invalid (none|low)");

    /* Password: only meaningful for LOW. Empty/missing keeps the stored one. */
    char keep_pw[64] = "";
    if (!strcmp(auth, "low")) {
        if (pw[0] == '\0') {
            struct json_object *old = dlm_load_doc(), *oc = NULL, *opw = NULL;
            if (old && json_object_object_get_ex(old, "connection", &oc) &&
                json_object_is_type(oc, json_type_object) &&
                json_object_object_get_ex(oc, "password", &opw) &&
                json_object_is_type(opw, json_type_string))
                snprintf(keep_pw, sizeof(keep_pw), "%s", json_object_get_string(opw));
            if (old) json_object_put(old);
            if (keep_pw[0] == '\0') DLM_FAIL("connection.password required for LOW authentication");
            pw = keep_pw;
        }
        if (!dlm_text_ok(pw, 31, 0)) DLM_FAIL("connection.password invalid (printable ASCII, max 31 chars)");
    } else {
        pw = "";
    }

    /* ---- reads ---- */
    struct json_object *reads = NULL;
    if (!json_object_object_get_ex(root, "reads", &reads) ||
        !json_object_is_type(reads, json_type_array))
        DLM_FAIL("missing reads array");
    size_t nreads = json_object_array_length(reads);
    if (nreads > DLM_MAX_READS) DLM_FAIL("too many read entries (max 32)");

    char terr[200];
    tag_registry_keep_device(root, MINIPLC_DLMS_MASTER_CFG, TAG_DLMS_DEVICE);

    struct json_object *out_reads = json_object_new_array();
    for (size_t i = 0; i < nreads; i++) {
        const char *err = "invalid read entry";
        struct json_object *r = dlm_read_norm(json_object_array_get_idx(reads, i), &err);
        if (!r) {
            json_object_put(out_reads);
            DLM_FAIL(err);
        }
        json_object_array_add(out_reads, r);
    }

    if (tag_registry_check_dlms(root, terr, sizeof(terr)) != 0) {
        json_object_put(out_reads);
        DLM_FAIL(terr);
    }
    const char *device = TAG_DLMS_DEVICE;
    (void)mbm_str_field(c, "deviceName", &device);

    /* ---- persist the normalised document (mode 0600: holds the password) ---- */
    struct json_object *doc = json_object_new_object();
    struct json_object *oc = json_object_new_object();
    json_object_object_add(oc, "deviceName",     json_object_new_string(device));
    json_object_object_add(oc, "enabled",        json_object_new_boolean(enabled));
    json_object_object_add(oc, "ip",             json_object_new_string(ip));
    json_object_object_add(oc, "port",           json_object_new_int(port));
    json_object_object_add(oc, "clientAddress",  json_object_new_int(client));
    json_object_object_add(oc, "serverAddress",  json_object_new_int(server));
    json_object_object_add(oc, "authentication", json_object_new_string(auth));
    if (!strcmp(auth, "low"))
        json_object_object_add(oc, "password",   json_object_new_string(pw));
    json_object_object_add(oc, "pollMs",         json_object_new_int(pollMs));
    json_object_object_add(doc, "connection", oc);
    json_object_object_add(doc, "reads", out_reads);
#undef DLM_FAIL
    json_object_put(root);   /* ip/auth/pw pointed into root: all copied by now */

    if (tag_write_file(MINIPLC_DLMS_MASTER_CFG,
                       json_object_to_json_string_ext(doc, JSON_C_TO_STRING_PRETTY), 0600) != 0) {
        json_object_put(doc);
        reply_json_error(conn, 500, "cannot write config");
        return 500;
    }
    (void)tag_registry_rebuild();
    json_object_put(doc);

    /* Apply: restart the dlms-poller process so it reloads the new config.
     * (The HMI needs no restart; its read-only view re-reads the file.) */
    restart_service("dlms-poller");
    send_empty(conn, 204);
    return 204;
}

static int handle_dlms_master(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (!strcmp(ri->request_method, "GET"))  return handle_dlms_master_get(conn);
    if (!strcmp(ri->request_method, "POST")) return handle_dlms_master_post(conn);
    reply_json_error(conn, 405, "method not allowed");
    return 405;
}

static int handle_dlms_master_status(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    if (strcmp(mg_get_request_info(conn)->request_method, "GET") != 0) {
        reply_json_error(conn, 405, "method not allowed");
        return 405;
    }
    uint16_t flags = 0;
    uint32_t errs = 0, ok = 0, last = 0;
    int alive = 0;
    if (mdcu_pool_is_open()) {
        alive = poller_alive(MDCU_SYS_DLM_ALIVE_SEC, MDCU_SYS_DLM_ALIVE_MAX_SEC);
        flags = mdcu_get_u16(MDCU_SYS_DLM_FLAGS);
        errs  = mdcu_get_u32(MDCU_SYS_DLM_ERRORS);
        ok    = mdcu_get_u32(MDCU_SYS_DLM_SUCCESS);
        last  = mdcu_get_u32(MDCU_SYS_DLM_LASTUPD_SEC);
    }
    /* A poller that isn't running (perhaps never started) can't vouch for its
     * "enabled" flag either; then the saved config says what should be. */
    int enabled = alive ? (flags & MDCU_SYS_DLM_FLAG_ENABLED) != 0
                        : config_enabled(MINIPLC_DLMS_MASTER_CFG);
    json_object *o = json_object_new_object();
    json_object_object_add(o, "connected",     json_object_new_boolean(alive && (flags & MDCU_SYS_DLM_FLAG_CONNECTED) != 0));
    json_object_object_add(o, "pollerRunning", json_object_new_boolean(alive));
    json_object_object_add(o, "enabled",       json_object_new_boolean(enabled));
    json_object_object_add(o, "errorCount",    json_object_new_int64((int64_t)errs));
    json_object_object_add(o, "successCount",  json_object_new_int64((int64_t)ok));
    json_object_object_add(o, "lastUpdateSec", json_object_new_int64((int64_t)last));
    reply_json_obj(conn, 200, o);
    return 200;
}

/* ===== Time zone ======================================================= */
/*
 * GET  /api/config/timezone        -> { timezone, available }
 * GET  /api/config/timezone/zones  -> { zones: ["Africa/Abidjan", ...] }
 * POST /api/config/timezone {timezone} -> 204
 *
 * The zone is applied the standard Linux way: /etc/localtime becomes a symlink
 * to /usr/share/zoneinfo/<zone> (replaced atomically) and the name is kept in
 * /etc/timezone. libc re-reads /etc/localtime, so the HMI's local-time clock
 * follows without a restart. The kernel / pool epoch stay UTC.
 *
 * `available` is false when the tzdata packages are not installed; then the
 * zone list is empty and POST is refused (nothing to point at).
 */
#define TZ_MAX_ZONES 900

/* Zone name -> safe relative path. Letters, digits, _ + - and '/', no "..",
 * no leading '/', and not inside the duplicate posix/ and right/ trees. */
static int tz_name_syntax_ok(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n == 0 || n > 64 || s[0] == '/' || strstr(s, "..")) return 0;
    if (!strncmp(s, "posix/", 6) || !strncmp(s, "right/", 6)) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') || c == '_' || c == '+' || c == '-' || c == '/'))
            return 0;
    }
    return 1;
}

/* Is `path` a real TZif file? */
static int tz_is_tzif(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char magic[4] = {0};
    size_t rd = fread(magic, 1, 4, f);
    fclose(f);
    return rd == 4 && !memcmp(magic, "TZif", 4);
}

static int tz_zone_exists(const char *name)
{
    char path[160];
    if (!tz_name_syntax_ok(name)) return 0;
    snprintf(path, sizeof(path), MINIPLC_ZONEINFO_DIR "/%s", name);
    return tz_is_tzif(path);
}

static int tz_cmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Collect "Region/City" style names. Top-level legacy alias directories and
 * single-word aliases (EST5EDT, GB, ...) are left out; "UTC" is kept. */
static void tz_walk(const char *rel, char **out, int *n, int depth)
{
    static const char *skip_top[] = { "posix", "right", "US", "Brazil", "Canada", "Chile",
                                      "Mexico", "Mideast", "SystemV", NULL };
    char dir[200];
    if (rel[0]) snprintf(dir, sizeof(dir), MINIPLC_ZONEINFO_DIR "/%s", rel);
    else        snprintf(dir, sizeof(dir), "%s", MINIPLC_ZONEINFO_DIR);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && *n < TZ_MAX_ZONES) {
        const char *nm = e->d_name;
        if (nm[0] == '.' || strchr(nm, '.')) continue;       /* ., .., zone.tab, tzdata.zi ... */
        char child[128];
        if (rel[0]) snprintf(child, sizeof(child), "%s/%s", rel, nm);
        else        snprintf(child, sizeof(child), "%s", nm);

        if (!rel[0]) {
            int skip = 0;
            for (int i = 0; skip_top[i]; i++) if (!strcmp(nm, skip_top[i])) skip = 1;
            if (skip) continue;
        }
        char full[260];
        snprintf(full, sizeof(full), MINIPLC_ZONEINFO_DIR "/%s", child);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 3) tz_walk(child, out, n, depth + 1);
        } else if (S_ISREG(st.st_mode) && tz_is_tzif(full)) {
            if (rel[0] || !strcmp(child, "UTC"))              /* need a Region/ prefix, or UTC */
                out[(*n)++] = strdup(child);
        }
    }
    closedir(d);
}

/* Current zone: /etc/timezone if valid, else the /etc/localtime link target,
 * else UTC. */
static void tz_current(char *out, size_t cap)
{
    FILE *f = fopen(MINIPLC_TIMEZONE_FILE, "r");
    if (f) {
        char line[96] = {0};
        if (fgets(line, sizeof(line), f)) {
            size_t n = strcspn(line, "\r\n");
            line[n] = '\0';
            if (tz_zone_exists(line)) { snprintf(out, cap, "%s", line); fclose(f); return; }
        }
        fclose(f);
    }
    char link[200];
    ssize_t n = readlink(MINIPLC_LOCALTIME, link, sizeof(link) - 1);
    if (n > 0) {
        link[n] = '\0';
        const char *pre = MINIPLC_ZONEINFO_DIR "/";
        if (!strncmp(link, pre, strlen(pre)) && tz_zone_exists(link + strlen(pre))) {
            snprintf(out, cap, "%s", link + strlen(pre));
            return;
        }
    }
    snprintf(out, cap, "UTC");
}

static int handle_timezone_zones(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn)) return 204;
    if (strcmp(mg_get_request_info(conn)->request_method, "GET") != 0) {
        reply_json_error(conn, 405, "method not allowed");
        return 405;
    }
    char **names = (char **)calloc(TZ_MAX_ZONES, sizeof(char *));
    int n = 0;
    if (names) tz_walk("", names, &n, 0);
    if (n > 1) qsort(names, (size_t)n, sizeof(char *), tz_cmp);

    struct json_object *arr = json_object_new_array();
    for (int i = 0; i < n; i++) {
        json_object_array_add(arr, json_object_new_string(names[i]));
        free(names[i]);
    }
    free(names);
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "zones", arr);
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_timezone(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn)) return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);

    if (!strcmp(ri->request_method, "GET")) {
        char cur[96];
        tz_current(cur, sizeof(cur));
        struct stat st;
        int avail = stat(MINIPLC_ZONEINFO_DIR, &st) == 0 && S_ISDIR(st.st_mode);
        struct json_object *o = json_object_new_object();
        json_object_object_add(o, "timezone", json_object_new_string(cur));
        json_object_object_add(o, "available", json_object_new_boolean(avail));
        reply_json_obj(conn, 200, o);
        return 200;
    }

    if (strcmp(ri->request_method, "POST") != 0) {
        reply_json_error(conn, 405, "method not allowed");
        return 405;
    }
    long long cl = ri->content_length;
    if (cl <= 0 || cl > 1024) { reply_json_error(conn, 400, "bad content length"); return 400; }
    char buf[1100];
    long long got = 0;
    while (got < cl) {
        int n = mg_read(conn, buf + got, (size_t)(cl - got));
        if (n <= 0) break;
        got += n;
    }
    buf[got] = 0;
    struct json_object *root = json_tokener_parse(buf);
    const char *name = NULL;
    if (!root || !mbm_str_field(root, "timezone", &name)) {
        if (root) json_object_put(root);
        reply_json_error(conn, 400, "missing timezone");
        return 400;
    }
    char zone[80];
    snprintf(zone, sizeof(zone), "%s", name);
    json_object_put(root);

    if (!tz_name_syntax_ok(zone)) { reply_json_error(conn, 400, "timezone name invalid"); return 400; }
    if (!tz_zone_exists(zone)) {
        reply_json_error(conn, 400, "unknown timezone (is the tzdata package installed?)");
        return 400;
    }

    /* /etc/localtime -> zoneinfo/<zone>, replaced atomically. */
    char target[160], tmp[] = MINIPLC_LOCALTIME ".new";
    snprintf(target, sizeof(target), MINIPLC_ZONEINFO_DIR "/%s", zone);
    (void)unlink(tmp);
    if (symlink(target, tmp) != 0 || rename(tmp, MINIPLC_LOCALTIME) != 0) {
        (void)unlink(tmp);
        reply_json_error(conn, 500, "cannot update /etc/localtime");
        return 500;
    }
    FILE *f = fopen(MINIPLC_TIMEZONE_FILE, "w");
    if (f) { fprintf(f, "%s\n", zone); fclose(f); }

    send_empty(conn, 204);
    return 204;
}

/* ===== NTP (chrony) time synchronisation =============================== */
/*
 * ntp.json (owned by firmware): { enabled, servers:[...], syncIntervalSec }.
 * POST rewrites /etc/chrony.conf from it and restarts chronyd (sysvinit).
 * Status/sync shell out to chronyc. The device ships without an RTC battery,
 * so an aggressive "makestep 1 -1" lets chrony jump the clock years on the
 * first good measurement instead of slewing forever.
 */

#define NTP_MAX_SERVERS   4
#define NTP_MIN_INTERVAL  16      /* 2^4  */
#define NTP_MAX_INTERVAL  8192    /* 2^13 */

/* Integer log2 for the poll exponent (interval is a power of two). Rounds
 * down; the caller has already clamped the interval to [16, 8192]. */
static int ntp_log2i(int v)
{
    int e = 0;
    while (v > 1) { v >>= 1; e++; }
    return e;
}

/* Servers are written verbatim into chrony.conf, so reject anything that
 * isn't a plain host/IP token (blocks config-injection via newlines etc.). */
static int ntp_server_ok(const char *s)
{
    if (!s || !*s) return 0;
    size_t n = strlen(s);
    if (n > 253) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') ||
                 c == '.' || c == '-' || c == '_' || c == ':';
        if (!ok) return 0;
    }
    return 1;
}

/* Default document: NTP off, one pool server, ~17 min poll. */
static struct json_object *ntp_default_doc(void)
{
    struct json_object *root = json_object_new_object();
    struct json_object *servers = json_object_new_array();
    json_object_array_add(servers, json_object_new_string("pool.ntp.org"));
    json_object_object_add(root, "enabled", json_object_new_boolean(0));
    json_object_object_add(root, "servers", servers);
    json_object_object_add(root, "syncIntervalSec", json_object_new_int(1024));
    return root;
}

/* Regenerate /etc/chrony.conf from the (already-validated) config document. */
static int ntp_write_chrony_conf(struct json_object *root)
{
    struct json_object *servers = NULL, *iv = NULL;
    json_object_object_get_ex(root, "servers", &servers);
    json_object_object_get_ex(root, "syncIntervalSec", &iv);
    int interval = iv ? json_object_get_int(iv) : 1024;
    if (interval < NTP_MIN_INTERVAL) interval = NTP_MIN_INTERVAL;
    if (interval > NTP_MAX_INTERVAL) interval = NTP_MAX_INTERVAL;
    int poll = ntp_log2i(interval);

    FILE *f = fopen(MINIPLC_CHRONY_CONF, "w");
    if (!f) return -errno;

    fputs("# Generated by plc-firmware from " MINIPLC_NTP_CFG " --- do not edit.\n", f);
    size_t ns = servers ? json_object_array_length(servers) : 0;
    for (size_t i = 0; i < ns && i < NTP_MAX_SERVERS; i++) {
        const char *host = json_object_get_string(json_object_array_get_idx(servers, i));
        if (ntp_server_ok(host))
            fprintf(f, "server %s iburst minpoll %d maxpoll %d\n", host, poll, poll);
    }
    /* No RTC battery: step the clock hard whenever it's off by >1s. */
    fputs("makestep 1 -1\n", f);
    fputs("driftfile /var/lib/chrony/drift\n", f);
    fputs("rtcsync\n", f);
    fputs("logdir /var/log/chrony\n", f);
    fclose(f);
    return 0;
}

/* Apply the config: enabled -> (re)write conf + restart chronyd;
 * disabled -> stop chronyd so it stops disciplining the clock. */
static void ntp_apply(struct json_object *root)
{
    struct json_object *en = NULL;
    int enabled = json_object_object_get_ex(root, "enabled", &en) &&
                  json_object_get_boolean(en);
    if (enabled) {
        ntp_write_chrony_conf(root);
        if (access("/etc/init.d/chronyd", X_OK) == 0)
            (void)system("/etc/init.d/chronyd restart >/dev/null 2>&1");
        else
            (void)system("systemctl try-restart chronyd 2>/dev/null");
    } else {
        if (access("/etc/init.d/chronyd", X_OK) == 0)
            (void)system("/etc/init.d/chronyd stop >/dev/null 2>&1");
        else
            (void)system("systemctl stop chronyd 2>/dev/null");
    }
}

static int handle_ntp_get(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    struct json_object *root = json_object_from_file(MINIPLC_NTP_CFG);
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        root = ntp_default_doc();
    }
    reply_json_obj(conn, 200, root);
    return 200;
}

static int handle_ntp_post(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    long long cl = mg_get_request_info(conn)->content_length;
    if (cl <= 0 || cl > 64 * 1024) {
        reply_json_error(conn, 400, "bad content length");
        return 400;
    }
    char *buf = (char *)malloc((size_t)cl + 1);
    if (!buf) { reply_json_error(conn, 500, "alloc"); return 500; }
    long long got = 0;
    while (got < cl) {
        int n = mg_read(conn, buf + got, (size_t)(cl - got));
        if (n <= 0) break;
        got += n;
    }
    buf[got] = 0;
    struct json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        reply_json_error(conn, 400, "invalid json");
        return 400;
    }

    /* ---- validate ---- */
    struct json_object *en = NULL, *servers = NULL, *iv = NULL;
    int enabled = json_object_object_get_ex(root, "enabled", &en) &&
                  json_object_get_boolean(en);

    if (!json_object_object_get_ex(root, "servers", &servers) ||
        !json_object_is_type(servers, json_type_array)) {
        json_object_put(root);
        reply_json_error(conn, 400, "missing servers array");
        return 400;
    }
    size_t ns = json_object_array_length(servers);
    if (ns > NTP_MAX_SERVERS) {
        json_object_put(root);
        reply_json_error(conn, 400, "too many servers");
        return 400;
    }
    size_t valid = 0;
    for (size_t i = 0; i < ns; i++) {
        const char *host = json_object_get_string(json_object_array_get_idx(servers, i));
        if (!ntp_server_ok(host)) {
            json_object_put(root);
            reply_json_error(conn, 400, "invalid server host");
            return 400;
        }
        valid++;
    }
    if (enabled && valid == 0) {
        json_object_put(root);
        reply_json_error(conn, 400, "at least one server required when enabled");
        return 400;
    }
    int interval = 1024;
    if (json_object_object_get_ex(root, "syncIntervalSec", &iv) &&
        json_object_is_type(iv, json_type_int))
        interval = json_object_get_int(iv);
    if (interval < NTP_MIN_INTERVAL || interval > NTP_MAX_INTERVAL) {
        json_object_put(root);
        reply_json_error(conn, 400, "syncIntervalSec out of range (16..8192)");
        return 400;
    }

    /* ---- persist ---- */
    (void)mkdir("/etc/plc", 0755);
    FILE *f = fopen(MINIPLC_NTP_CFG, "w");
    if (!f) {
        json_object_put(root);
        reply_json_error(conn, 500, "cannot write config");
        return 500;
    }
    const char *js = json_object_to_json_string_ext(root, JSON_C_TO_STRING_PRETTY);
    fputs(js, f);
    fputc('\n', f);
    fclose(f);

    /* ---- apply ---- */
    ntp_apply(root);
    json_object_put(root);

    send_empty(conn, 204);
    return 204;
}

static int handle_ntp(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (!strcmp(ri->request_method, "GET"))
        return handle_ntp_get(conn, cbdata);
    if (!strcmp(ri->request_method, "POST"))
        return handle_ntp_post(conn, cbdata);
    reply_json_error(conn, 405, "method not allowed");
    return 405;
}

/* Grab a line from `chronyc tracking` whose key matches; returns the text
 * after the ':' (trimmed) into out, or an empty string. */
static void chronyc_field(const char *text, const char *key, char *out, size_t out_sz)
{
    out[0] = 0;
    const char *p = strstr(text, key);
    if (!p) return;
    p = strchr(p, ':');
    if (!p) return;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    size_t i = 0;
    while (*p && *p != '\n' && *p != '\r' && i + 1 < out_sz)
        out[i++] = *p++;
    while (i > 0 && (out[i - 1] == ' ' || out[i - 1] == '\t')) i--;
    out[i] = 0;
}

static int handle_ntp_status(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (strcmp(ri->request_method, "GET") != 0) {
        reply_json_error(conn, 405, "method not allowed");
        return 405;
    }

    int synchronized = 0, stratum = 0;
    double offsetSec = 0.0;
    long lastSyncSec = 0;
    char server[128] = "";

    char text[4096];
    size_t total = 0;
    FILE *p = popen("chronyc -n tracking 2>/dev/null", "r");
    if (p) {
        size_t n;
        while (total + 1 < sizeof(text) &&
               (n = fread(text + total, 1, sizeof(text) - 1 - total, p)) > 0)
            total += n;
        pclose(p);
    }
    text[total] = 0;

    if (total > 0) {
        char field[256];

        /* "Reference ID    : C0248F82 (time.example.com)" --- prefer the
         * parenthesised name, else the raw ref id. "00000000" means unsync. */
        chronyc_field(text, "Reference ID", field, sizeof(field));
        const char *lp = strchr(field, '(');
        if (lp) {
            lp++;
            size_t i = 0;
            while (lp[i] && lp[i] != ')' && i + 1 < sizeof(server)) { server[i] = lp[i]; i++; }
            server[i] = 0;
        } else {
            snprintf(server, sizeof(server), "%s", field);
        }
        int refid_unset = (strncmp(field, "00000000", 8) == 0);

        chronyc_field(text, "Stratum", field, sizeof(field));
        stratum = atoi(field);

        /* "Last offset     : +0.000001234 seconds" */
        chronyc_field(text, "Last offset", field, sizeof(field));
        offsetSec = atof(field);

        /* "Ref time (UTC)  : Fri Feb 03 12:00:00 2023" -> epoch */
        chronyc_field(text, "Ref time", field, sizeof(field));
        struct tm tm;
        memset(&tm, 0, sizeof(tm));
        if (strptime(field, "%a %b %d %H:%M:%S %Y", &tm))
            lastSyncSec = (long)timegm(&tm);

        /* "Leap status     : Normal" and a sane stratum => synchronised. */
        chronyc_field(text, "Leap status", field, sizeof(field));
        synchronized = !refid_unset && stratum >= 1 && stratum <= 15 &&
                       strncmp(field, "Normal", 6) == 0;
    }

    json_object *o = json_object_new_object();
    json_object_object_add(o, "synchronized", json_object_new_boolean(synchronized));
    json_object_object_add(o, "server",       json_object_new_string(server));
    json_object_object_add(o, "stratum",      json_object_new_int(stratum));
    json_object_object_add(o, "offsetSec",    json_object_new_double(offsetSec));
    json_object_object_add(o, "lastSyncSec",  json_object_new_int64((int64_t)lastSyncSec));
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_ntp_sync(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (strcmp(ri->request_method, "POST") != 0) {
        reply_json_error(conn, 405, "method not allowed");
        return 405;
    }
    /* Force an immediate correction. -a also asks the sources for a refresh. */
    (void)system("chronyc makestep >/dev/null 2>&1");
    send_empty(conn, 204);
    return 204;
}

static int handle_config_get(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    struct json_object *root = json_object_new_object();
    json_object *gpio = json_object_new_object();
    json_object_object_add(gpio, "chip", json_object_new_string(s_cfg->gpio_chip));
    json_object *di = json_object_new_array();
    json_object *dol = json_object_new_array();
    for (int i = 0; i < MINIPLC_GPIO_CHANNELS; i++) {
        json_object_array_add(di, json_object_new_int(s_cfg->di_line[i]));
        json_object_array_add(dol, json_object_new_int(s_cfg->do_line[i]));
    }
    json_object_object_add(gpio, "di_lines", di);
    json_object_object_add(gpio, "do_lines", dol);
    json_object_object_add(root, "gpio", gpio);
    json_object_object_add(root, "scan_ms", json_object_new_int((int32_t)s_cfg->scan_ms));
    reply_json_obj(conn, 200, root);
    return 200;
}

static int handle_config_post(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    long long cl = mg_get_request_info(conn)->content_length;
    if (cl <= 0 || cl > 65536) {
        reply_json_error(conn, 400, "bad content length");
        return 400;
    }
    char *buf = (char *)malloc((size_t)cl + 1);
    if (!buf) {
        reply_json_error(conn, 500, "alloc");
        return 500;
    }
    long long got = 0;
    while (got < cl) {
        int n = mg_read(conn, buf + got, (size_t)(cl - got));
        if (n <= 0)
            break;
        got += n;
    }
    buf[got] = 0;
    json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root) {
        reply_json_error(conn, 400, "invalid json");
        return 400;
    }

    json_object *scan = NULL;
    if (json_object_object_get_ex(root, "scan_ms", &scan) && json_object_is_type(scan, json_type_int)) {
        uint32_t sm = (uint32_t)json_object_get_int(scan);
        if (sm >= 1u && sm <= 100u) {
            s_cfg->scan_ms = sm;
            plc_engine_set_scan_ms(sm);
        }
    }

    json_object *gpio = NULL;
    if (json_object_object_get_ex(root, "gpio", &gpio) && json_object_is_type(gpio, json_type_object)) {
        json_object *chip = NULL;
        if (json_object_object_get_ex(gpio, "chip", &chip) && json_object_is_type(chip, json_type_string))
            snprintf(s_cfg->gpio_chip, sizeof(s_cfg->gpio_chip), "%s", json_object_get_string(chip));

        json_object *di = NULL;
        json_object *dol = NULL;
        if (json_object_object_get_ex(gpio, "di_lines", &di) && json_object_is_type(di, json_type_array)) {
            int n = json_object_array_length(di);
            for (int i = 0; i < MINIPLC_GPIO_CHANNELS && i < n; i++)
                s_cfg->di_line[i] = json_object_get_int(json_object_array_get_idx(di, i));
        }
        if (json_object_object_get_ex(gpio, "do_lines", &dol) && json_object_is_type(dol, json_type_array)) {
            int n = json_object_array_length(dol);
            for (int i = 0; i < MINIPLC_GPIO_CHANNELS && i < n; i++)
                s_cfg->do_line[i] = json_object_get_int(json_object_array_get_idx(dol, i));
        }
        gpio_gpiod_shutdown();
        gpio_gpiod_init(s_cfg);
    }

    mkdir("/etc/plc", 0755);
    device_config_save_file(MINIPLC_CONFIG_FILE, s_cfg);
    json_object_put(root);

    send_empty(conn, 204);
    return 204;
}

static int handle_plugins(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    struct json_object *arr = json_object_new_array();
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "plugins", arr);
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_plugin_status(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "id", json_object_new_string("none"));
    json_object_object_add(o, "state", json_object_new_string("not_implemented"));
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_system_time(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (!strcmp(ri->request_method, "GET"))
        return handle_system_time_get(conn, cbdata);
    if (!strcmp(ri->request_method, "POST"))
        return handle_system_time_post(conn, cbdata);
    reply_json_error(conn, 405, "method not allowed");
    return 405;
}

static int handle_plugins_tree(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    const char *uri = ri->local_uri ? ri->local_uri : "";
    if (!strcmp(uri, "/api/plugins"))
        return handle_plugins(conn, cbdata);
    if (strstr(uri, "/status") != NULL)
        return handle_plugin_status(conn, cbdata);
    reply_json_error(conn, 404, "not found");
    return 404;
}

static int handle_system_version(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;

    char pretty[256] = "unknown";
    char ver[128] = "";
    char line[512];
    FILE *f = fopen("/etc/os-release", "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "PRETTY_NAME=", 12) == 0) {
                sscanf(line, "PRETTY_NAME=\"%255[^\"]\"", pretty);
            }
            if (strncmp(line, "VERSION_ID=", 11) == 0) {
                sscanf(line, "VERSION_ID=\"%127[^\"]\"", ver);
            }
        }
        fclose(f);
    }

    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "firmware", json_object_new_string(MINIPLC_FW_VERSION));
    json_object_object_add(o, "os", json_object_new_string(pretty));
    json_object_object_add(o, "version_id", json_object_new_string(ver));
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_system_time_get(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    gmtime_r(&ts.tv_sec, &tm);
    char buf[64];
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);

    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "utc", json_object_new_string(buf));
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_system_time_post(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    long long cl = mg_get_request_info(conn)->content_length;
    if (cl <= 0 || cl > 512)
        return 400;
    char *buf = (char *)malloc((size_t)cl + 1);
    long long got = 0;
    while (got < cl) {
        int n = mg_read(conn, buf + got, (size_t)(cl - got));
        if (n <= 0)
            break;
        got += n;
    }
    buf[got] = 0;
    json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root)
        return 400;
    json_object *utc = NULL;
    if (json_object_object_get_ex(root, "utc", &utc) && json_object_is_type(utc, json_type_string)) {
        /* Minimal: parse ISO date — optional on embedded */
        (void)json_object_get_string(utc);
    }
    json_object_put(root);
    send_empty(conn, 204);
    return 204;
}

static int handle_update_status(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "state", json_object_new_string("idle"));
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_hmi_status(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;

    struct json_object *mf = json_object_from_file(MINIPLC_PROJECT_MANIFEST);
    int screens = 0;
    if (mf) {
        json_object *sc = NULL;
        if (json_object_object_get_ex(mf, "screens", &sc) && json_object_is_type(sc, json_type_array))
            screens = json_object_array_length(sc);
        json_object_put(mf);
    }

    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "manifest_loaded", json_object_new_boolean(access(MINIPLC_PROJECT_MANIFEST, R_OK) == 0));
    json_object_object_add(o, "screens", json_object_new_int(screens));
    reply_json_obj(conn, 200, o);
    return 200;
}

static int handle_hmi_reload(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;
    restart_hmi();
    send_empty(conn, 204);
    return 204;
}

/* ===== MDCU shared register pool (universal process image) ============== */

/* GET /api/regs?start=N&count=M
 * Bulk read of the shared pool. Response: {"start":N,"count":M,"values":[...]}
 * The web UI's Overview/Monitor pages poll this; values are raw uint16 words. */
static int handle_regs(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;

    const struct mg_request_info *ri = mg_get_request_info(conn);
    unsigned long start = 0, count = 8;
    if (ri->query_string) {
        size_t qlen = strlen(ri->query_string);
        char tmp[32];
        if (mg_get_var(ri->query_string, qlen, "start", tmp, sizeof(tmp)) > 0)
            start = strtoul(tmp, NULL, 10);
        if (mg_get_var(ri->query_string, qlen, "count", tmp, sizeof(tmp)) > 0)
            count = strtoul(tmp, NULL, 10);
    }

    if (count == 0)
        count = 1;
    if (count > 1000) /* cap response size */
        count = 1000;
    if (start >= MDCU_POOL_REGS) {
        reply_json_error(conn, 400, "start out of range");
        return 400;
    }
    if (start + count > MDCU_POOL_REGS)
        count = MDCU_POOL_REGS - start;

    if (!mdcu_pool_is_open()) {
        reply_json_error(conn, 503, "register pool unavailable");
        return 503;
    }

    uint16_t buf[1000];
    if (mdcu_read_block((uint32_t)start, buf, (uint32_t)count) != 0) {
        reply_json_error(conn, 500, "pool read failed");
        return 500;
    }

    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "start", json_object_new_int((int)start));
    json_object_object_add(o, "count", json_object_new_int((int)count));
    struct json_object *arr = json_object_new_array();
    for (uint32_t i = 0; i < count; i++)
        json_object_array_add(arr, json_object_new_int((int)buf[i]));
    json_object_object_add(o, "values", arr);
    reply_json_obj(conn, 200, o);
    return 200;
}

typedef struct {
    const char *name;
    uint32_t    base;
    uint32_t    len;
    const char *writer;
} mdcu_range_desc_t;

static const mdcu_range_desc_t k_ranges[] = {
    { "S_system",  MDCU_RNG_S_BASE, MDCU_RNG_S_LEN, "hmi/firmware" },
    { "I_local_io", MDCU_RNG_I_BASE, MDCU_RNG_I_LEN, "firmware" },
    { "R_general", MDCU_RNG_R_BASE, MDCU_RNG_R_LEN, "any" },
};

/* GET /api/regmap
 * Static metadata describing the pool: range layout + system tags
 * (all tags: GET /api/tags). */
static int handle_regmap(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (handle_options(conn))
        return 204;

    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "version", json_object_new_int(1));
    json_object_object_add(o, "pool_regs", json_object_new_int((int)MDCU_POOL_REGS));

    struct json_object *ranges = json_object_new_array();
    for (size_t i = 0; i < sizeof(k_ranges) / sizeof(k_ranges[0]); i++) {
        struct json_object *r = json_object_new_object();
        json_object_object_add(r, "name", json_object_new_string(k_ranges[i].name));
        json_object_object_add(r, "base", json_object_new_int((int)k_ranges[i].base));
        json_object_object_add(r, "len", json_object_new_int((int)k_ranges[i].len));
        json_object_object_add(r, "writer", json_object_new_string(k_ranges[i].writer));
        json_object_array_add(ranges, r);
    }
    json_object_object_add(o, "ranges", ranges);

    struct json_object *tags = json_object_new_array();
    for (size_t i = 0; i < tag_registry_sys_count; i++) {
        const tag_sys_t *y = &tag_registry_sys[i];
        struct json_object *t = json_object_new_object();
        json_object_object_add(t, "reg", json_object_new_int((int)y->reg));
        json_object_object_add(t, "name", json_object_new_string(y->id));
        json_object_object_add(t, "type", json_object_new_string(mdcu_tag_type_name((mdcu_tag_type_t)y->type)));
        json_object_object_add(t, "scale", json_object_new_double(y->scale));
        json_object_object_add(t, "unit", json_object_new_string(y->unit));
        json_object_object_add(t, "access", json_object_new_string("r"));
        json_object_object_add(t, "desc", json_object_new_string(y->description));
        json_object_array_add(tags, t);
    }
    json_object_object_add(o, "tags", tags);

    reply_json_obj(conn, 200, o);
    return 200;
}

struct mg_context *rest_api_start(DeviceConfig *cfg)
{
    s_cfg = cfg;

    const char *opts[] = {
        "listening_ports",
        MINIPLC_HTTP_PORT,
        "num_threads",
        "4",
        "max_request_size",
        "33554432",
        NULL,
    };

    struct mg_context *ctx = mg_start(NULL, NULL, opts);
    if (!ctx)
        return NULL;

    mg_set_request_handler(ctx, "/api/status", handle_status, NULL);
    mg_set_request_handler(ctx, "/api/program/start", handle_program_start, NULL);
    mg_set_request_handler(ctx, "/api/program/stop", handle_program_stop, NULL);
    mg_set_request_handler(ctx, "/api/registers", handle_registers, NULL);
    mg_set_request_handler(ctx, "/api/regs", handle_regs, NULL);
    mg_set_request_handler(ctx, "/api/regmap", handle_regmap, NULL);
    rest_tags_register(ctx);
    mg_set_request_handler(ctx, "/api/io", handle_io_get, NULL);
    mg_set_request_handler(ctx, "/api/io/do", handle_io_do_post, NULL);
    mg_set_request_handler(ctx, "/api/project/upload", handle_project_upload, NULL);
    mg_set_request_handler(ctx, "/api/project/apply", handle_project_apply, NULL);
    mg_set_request_handler(ctx, "/api/config", handle_config, NULL);
    /* More-specific than /api/config; civetweb routes by longest matching prefix. */
    mg_set_request_handler(ctx, "/api/config/modbus/master/status", handle_modbus_master_status, NULL);
    mg_set_request_handler(ctx, "/api/config/modbus/master", handle_modbus_master, NULL);
    mg_set_request_handler(ctx, "/api/config/dlms/master/status", handle_dlms_master_status, NULL);
    mg_set_request_handler(ctx, "/api/config/dlms/master", handle_dlms_master, NULL);
    mg_set_request_handler(ctx, "/api/config/timezone/zones", handle_timezone_zones, NULL);
    mg_set_request_handler(ctx, "/api/config/timezone", handle_timezone, NULL);
    /* NTP: register more-specific status/sync before the bare config route. */
    mg_set_request_handler(ctx, "/api/config/ntp/status", handle_ntp_status, NULL);
    mg_set_request_handler(ctx, "/api/config/ntp/sync", handle_ntp_sync, NULL);
    mg_set_request_handler(ctx, "/api/config/ntp", handle_ntp, NULL);
    mg_set_request_handler(ctx, "/api/plugins", handle_plugins_tree, NULL);
    mg_set_request_handler(ctx, "/api/system/version", handle_system_version, NULL);
    mg_set_request_handler(ctx, "/api/system/time", handle_system_time, NULL);
    mg_set_request_handler(ctx, "/api/system/update/status", handle_update_status, NULL);
    mg_set_request_handler(ctx, "/api/hmi/status", handle_hmi_status, NULL);
    mg_set_request_handler(ctx, "/api/hmi/reload", handle_hmi_reload, NULL);

    return ctx;
}

void rest_api_stop(struct mg_context *ctx)
{
    if (ctx)
        mg_stop(ctx);
}
