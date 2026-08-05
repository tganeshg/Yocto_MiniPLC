/**
 * @file modbus.c
 * Modbus TCP Master wrapper. Owns a single slave connection plus a list of
 * poll entries. On every poll cycle each enabled entry is fetched and its raw
 * words are mirrored into the unified register pool at the entry's pool
 * address. All exported function names use the mb_ prefix to avoid colliding
 * with libmodbus's own modbus_* symbols (called through lmb_* shims in
 * libmodbus_bridge.c).
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <json-c/json.h>
#include <mdcu_pool.h>
#include <mdcu_regmap.h>
#include "modbus.h"
#include "libmodbus_bridge.h"

/* Persistent config, shared with the firmware REST server: firmware writes it
 * on POST /api/config/modbus/master, the HMI reads it on start / restart. */
static const char *CONFIG_FILE = "/etc/plc/modbus_master.json";

/**********************
 *  STATIC VARIABLES
 **********************/
static mb_conn_t     modbus_conn = {
    .xport      = MB_XPORT_TCP,
    .ip_address = "",
    .port       = MODBUS_DEFAULT_PORT,
    .serial_port = "",
    .baud       = 9600,
    .parity     = 'N',
    .data_bits  = 8,
    .stop_bits  = 1,
    .poll_ms    = MODBUS_DEFAULT_POLL_MS,
    .enabled    = false,
    .connected  = false,
};

static mb_read_t     modbus_reads[MODBUS_MAX_READS];
static int           modbus_read_n = 0;

static modbus_data_t modbus_data = {0};
static void         *modbus_ctx  = NULL;
static uint8_t       modbus_cur_unit = 0xFF;  /* slave id currently set on ctx */

/**********************
 *  SMALL HELPERS
 **********************/
int mb_dtype_regs(mb_dtype_t dt)
{
    switch (dt) {
        case MB_DT_U32:
        case MB_DT_I32:
        case MB_DT_F32: return 2;
        case MB_DT_U64:
        case MB_DT_I64:
        case MB_DT_F64: return 4;
        default:        return 1;   /* bool, u16, i16, string(fallback) */
    }
}

/* Registers to read for one element of a poll entry (string is length-driven). */
static int mb_elem_regs(const mb_read_t *e)
{
    if (e->dtype == MB_DT_STR) {
        int r = (e->str_len + 1) / 2;
        return r < 1 ? 1 : r;
    }
    return mb_dtype_regs(e->dtype);
}

static inline uint16_t mb_swap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

/* Map a wordOrder string to the (word_swap, byte_swap) pair. Canonical target
 * is ABCD; hi/lo are accepted as legacy aliases for ABCD/CDAB. */
static void wordorder_from_str(const char *s, bool *word_swap, bool *byte_swap)
{
    *word_swap = false;
    *byte_swap = false;
    if (!s) return;
    if      (!strcmp(s, "ABCD")) { *word_swap = false; *byte_swap = false; }
    else if (!strcmp(s, "BADC")) { *word_swap = false; *byte_swap = true;  }
    else if (!strcmp(s, "CDAB")) { *word_swap = true;  *byte_swap = false; }
    else if (!strcmp(s, "DCBA")) { *word_swap = true;  *byte_swap = true;  }
    else if (!strcmp(s, "hi"))   { *word_swap = false; *byte_swap = false; }
    else if (!strcmp(s, "lo"))   { *word_swap = true;  *byte_swap = false; }
}

const char *mb_fn_label(mb_fn_t fn)
{
    switch (fn) {
        case MB_FN_COIL:     return "Coil";
        case MB_FN_DISCRETE: return "Discrete";
        case MB_FN_INPUT:    return "Input";
        case MB_FN_HOLDING:  return "Holding";
        default:             return "?";
    }
}

static int fn_is_bit(mb_fn_t fn) { return fn == MB_FN_COIL || fn == MB_FN_DISCRETE; }

static mb_fn_t fn_from_str(const char *s, int *ok)
{
    *ok = 1;
    if (!s) { *ok = 0; return MB_FN_HOLDING; }
    if (!strcmp(s, "coil"))     return MB_FN_COIL;
    if (!strcmp(s, "discrete")) return MB_FN_DISCRETE;
    if (!strcmp(s, "input"))    return MB_FN_INPUT;
    if (!strcmp(s, "holding"))  return MB_FN_HOLDING;
    *ok = 0;
    return MB_FN_HOLDING;
}

static mb_dtype_t dtype_from_str(const char *s, int *ok)
{
    *ok = 1;
    if (!s) { *ok = 0; return MB_DT_U16; }
    if (!strcmp(s, "bool") || !strcmp(s, "bit")) return MB_DT_BOOL;
    if (!strcmp(s, "uint16"))  return MB_DT_U16;
    if (!strcmp(s, "int16"))   return MB_DT_I16;
    if (!strcmp(s, "uint32"))  return MB_DT_U32;
    if (!strcmp(s, "int32"))   return MB_DT_I32;
    if (!strcmp(s, "uint64"))  return MB_DT_U64;
    if (!strcmp(s, "int64"))   return MB_DT_I64;
    if (!strcmp(s, "float32")) return MB_DT_F32;
    if (!strcmp(s, "float64")) return MB_DT_F64;
    if (!strcmp(s, "string"))  return MB_DT_STR;
    *ok = 0;
    return MB_DT_U16;
}

/* Publish live master counters into the SYS pool block so the firmware REST
 * server (a separate process) can serve GET .../status from the shared pool. */
static void mb_publish_status(void)
{
    if (!mdcu_pool_is_open())
        return;
    uint16_t flags = 0;
    if (modbus_conn.connected) flags |= MDCU_SYS_MBM_FLAG_CONNECTED;
    if (modbus_conn.enabled)   flags |= MDCU_SYS_MBM_FLAG_ENABLED;
    (void)mdcu_set_u16(MDCU_SYS_MBM_FLAGS,       flags);
    (void)mdcu_set_u32(MDCU_SYS_MBM_ERRORS,      modbus_data.error_count);
    (void)mdcu_set_u32(MDCU_SYS_MBM_SUCCESS,     modbus_data.success_count);
    (void)mdcu_set_u32(MDCU_SYS_MBM_LASTUPD_SEC, modbus_data.last_update_time);
}

/**********************
 *   CONNECTION
 **********************/
static void mb_disconnect(void)
{
    if (modbus_ctx != NULL) {
        lmb_close(modbus_ctx);
        lmb_free(modbus_ctx);
        modbus_ctx = NULL;
    }
    modbus_cur_unit = 0xFF;
    modbus_conn.connected = false;
    mb_publish_status();
}

static int mb_connect(void)
{
    if (modbus_conn.connected)
        return 0;

    if (modbus_conn.xport == MB_XPORT_RTU) {
        if (modbus_conn.serial_port[0] == '\0')
            return -1;
        modbus_ctx = lmb_new_rtu(modbus_conn.serial_port, (int)modbus_conn.baud,
                                 modbus_conn.parity, (int)modbus_conn.data_bits,
                                 (int)modbus_conn.stop_bits);
        if (modbus_ctx == NULL) {
            fprintf(stderr, "[MODBUS] new_rtu failed for %s @%u %c%u%u\n",
                    modbus_conn.serial_port, modbus_conn.baud, modbus_conn.parity,
                    modbus_conn.data_bits, modbus_conn.stop_bits);
            return -1;
        }
    } else {
        if (modbus_conn.ip_address[0] == '\0')
            return -1;
        modbus_ctx = lmb_new_tcp(modbus_conn.ip_address, (int)modbus_conn.port);
        if (modbus_ctx == NULL) {
            fprintf(stderr, "[MODBUS] new_tcp failed for %s:%u\n",
                    modbus_conn.ip_address, modbus_conn.port);
            return -1;
        }
    }
    lmb_set_response_timeout(modbus_ctx, 2, 0);

    if (lmb_connect(modbus_ctx) == -1) {
        if (modbus_conn.xport == MB_XPORT_RTU)
            fprintf(stderr, "[MODBUS] connect to %s failed: %s\n",
                    modbus_conn.serial_port, lmb_strerror(errno));
        else
            fprintf(stderr, "[MODBUS] connect to %s:%u failed: %s\n",
                    modbus_conn.ip_address, modbus_conn.port, lmb_strerror(errno));
        lmb_free(modbus_ctx);
        modbus_ctx = NULL;
        modbus_conn.connected = false;
        mb_publish_status();
        return -1;
    }

    modbus_cur_unit = 0xFF;
    modbus_conn.connected = true;
    if (modbus_conn.xport == MB_XPORT_RTU)
        printf("[MODBUS] Connected to %s @%u %c%u%u\n",
               modbus_conn.serial_port, modbus_conn.baud, modbus_conn.parity,
               modbus_conn.data_bits, modbus_conn.stop_bits);
    else
        printf("[MODBUS] Connected to %s:%u\n", modbus_conn.ip_address, modbus_conn.port);
    mb_publish_status();
    return 0;
}

/* Ensure the ctx targets `unit` before a transaction. */
static int mb_select_unit(uint8_t unit)
{
    if (modbus_cur_unit == unit)
        return 0;
    if (lmb_set_slave(modbus_ctx, (int)unit) != 0) {
        fprintf(stderr, "[MODBUS] set_slave(%u) failed: %s\n", unit, lmb_strerror(errno));
        return -1;
    }
    modbus_cur_unit = unit;
    return 0;
}

/**********************
 *   POLLING
 **********************/
/* Fetch one entry and mirror it into the pool. Multi-register numeric elements
 * are normalized to canonical ABCD (hi-word/hi-byte first) per the entry's word
 * order; bool extracts a single bit as 0/1; string stores raw characters.
 * Returns 0 on success, -1 on a transport error (caller drops the link). */
static int mb_poll_entry(const mb_read_t *e)
{
    if (mb_select_unit(e->unit_id) != 0)
        return -1;

    if (fn_is_bit(e->fn)) {
        /* Bit tables: read `quantity` bits, store each as one pool word 0/1. */
        uint16_t nb = e->quantity;
        if (nb > MODBUS_MAX_XFER_BITS) nb = MODBUS_MAX_XFER_BITS;
        uint8_t bits[MODBUS_MAX_XFER_BITS];
        int rc = (e->fn == MB_FN_COIL)
                     ? lmb_read_bits(modbus_ctx, (int)e->address, (int)nb, bits)
                     : lmb_read_input_bits(modbus_ctx, (int)e->address, (int)nb, bits);
        if (rc == -1)
            return -1;
        if (mdcu_pool_is_open()) {
            uint16_t words[MODBUS_MAX_XFER_BITS];
            for (uint16_t i = 0; i < nb; i++)
                words[i] = bits[i] ? 1u : 0u;
            (void)mdcu_write_block(e->pool_address, words, nb);
        }
        return 0;
    }

    /* Register tables. Transfer size depends on the data type:
     *   bool   -> quantity registers (one bit extracted from each)
     *   string -> ceil(len/2) registers (single string)
     *   other  -> quantity * elem_regs registers                          */
    int regs = mb_elem_regs(e);
    long total;
    if (e->dtype == MB_DT_BOOL)      total = e->quantity;
    else if (e->dtype == MB_DT_STR)  total = regs;
    else                             total = (long)e->quantity * regs;
    if (total < 1) total = 1;
    if (total > MODBUS_MAX_XFER_REGS) total = MODBUS_MAX_XFER_REGS;

    uint16_t raw[MODBUS_MAX_XFER_REGS];
    int rc = (e->fn == MB_FN_INPUT)
                 ? lmb_read_input_registers(modbus_ctx, (int)e->address, (int)total, raw)
                 : lmb_read_registers(modbus_ctx, (int)e->address, (int)total, raw);
    if (rc == -1)
        return -1;

    if (!mdcu_pool_is_open())
        return 0;

    uint16_t out[MODBUS_MAX_XFER_REGS];
    long nwords;

    if (e->dtype == MB_DT_BOOL) {
        /* Extract bit_index from each register -> 0/1. */
        for (long i = 0; i < total; i++)
            out[i] = ((raw[i] >> e->bit_index) & 1u) ? 1u : 0u;
        nwords = total;
    } else if (e->dtype == MB_DT_STR) {
        /* Raw characters; honour byte swap for endianness, ignore word swap. */
        for (long i = 0; i < total; i++)
            out[i] = e->byte_swap ? mb_swap16(raw[i]) : raw[i];
        nwords = total;
    } else {
        /* Normalize each element to canonical ABCD. byte_swap flips the bytes
         * within every 16-bit word; word_swap reverses the words of the element.
         * The two axes are independent, so order does not matter. */
        int per = regs;
        long i;
        for (i = 0; i + per <= total; i += per) {
            uint16_t tmp[4];
            for (int j = 0; j < per; j++)
                tmp[j] = e->byte_swap ? mb_swap16(raw[i + j]) : raw[i + j];
            if (e->word_swap) {
                for (int a = 0, b = per - 1; a < b; a++, b--) {
                    uint16_t t = tmp[a]; tmp[a] = tmp[b]; tmp[b] = t;
                }
            }
            for (int j = 0; j < per; j++)
                out[i + j] = tmp[j];
        }
        nwords = i;  /* whole elements only */
    }

    if (nwords > 0)
        (void)mdcu_write_block(e->pool_address, out, (uint16_t)nwords);
    return 0;
}

void mb_poll_all(void)
{
    if (!modbus_conn.enabled) {
        if (modbus_conn.connected)
            mb_disconnect();
        return;
    }

    if (!modbus_conn.connected) {
        if (mb_connect() != 0)
            return;  /* retry next cycle */
    }

    int any_ok = 0;
    for (int i = 0; i < modbus_read_n; i++) {
        const mb_read_t *e = &modbus_reads[i];
        if (!e->enabled)
            continue;
        if (mb_poll_entry(e) == 0) {
            modbus_data.success_count++;
            any_ok = 1;
        } else {
            modbus_data.error_count++;
            fprintf(stderr, "[MODBUS] read '%s' failed: %s\n", e->name, lmb_strerror(errno));
            /* Transport is likely broken; drop and reconnect next cycle. */
            mb_disconnect();
            mb_publish_status();
            return;
        }
    }

    if (any_ok)
        modbus_data.last_update_time = (uint32_t)time(NULL);
    mb_publish_status();
}

uint32_t mb_poll_interval_ms(void)
{
    return modbus_conn.poll_ms ? modbus_conn.poll_ms : MODBUS_DEFAULT_POLL_MS;
}

/**********************
 *   ACCESSORS
 **********************/
int mb_get_conn(mb_conn_t *out)
{
    if (!out) return -1;
    memcpy(out, &modbus_conn, sizeof(*out));
    return 0;
}

int mb_read_count(void) { return modbus_read_n; }

int mb_get_read(int idx, mb_read_t *out)
{
    if (!out || idx < 0 || idx >= modbus_read_n) return -1;
    memcpy(out, &modbus_reads[idx], sizeof(*out));
    return 0;
}

int mb_get_data(modbus_data_t *out)
{
    if (!out) return -1;
    memcpy(out, &modbus_data, sizeof(*out));
    return 0;
}

bool mb_is_connected(void)
{
    return modbus_conn.connected && (modbus_ctx != NULL);
}

/**********************
 *   CONFIG (JSON)
 **********************/
static int json_get_int(struct json_object *o, const char *key, int dflt)
{
    struct json_object *j = NULL;
    if (json_object_object_get_ex(o, key, &j))
        return json_object_get_int(j);
    return dflt;
}

static bool json_get_bool(struct json_object *o, const char *key, bool dflt)
{
    struct json_object *j = NULL;
    if (json_object_object_get_ex(o, key, &j))
        return json_object_get_boolean(j) ? true : false;
    return dflt;
}

static const char *json_get_str(struct json_object *o, const char *key, const char *dflt)
{
    struct json_object *j = NULL;
    if (json_object_object_get_ex(o, key, &j) && json_object_is_type(j, json_type_string))
        return json_object_get_string(j);
    return dflt;
}

static void mb_set_defaults(void)
{
    modbus_conn.xport     = MB_XPORT_TCP;
    modbus_conn.ip_address[0] = '\0';
    modbus_conn.port      = MODBUS_DEFAULT_PORT;
    modbus_conn.serial_port[0] = '\0';
    modbus_conn.baud      = 9600;
    modbus_conn.parity    = 'N';
    modbus_conn.data_bits = 8;
    modbus_conn.stop_bits = 1;
    modbus_conn.poll_ms   = MODBUS_DEFAULT_POLL_MS;
    modbus_conn.enabled   = false;
    /* keep runtime .connected as-is */
    modbus_read_n = 0;
}

void mb_load_config(void)
{
    mb_set_defaults();

    FILE *f = fopen(CONFIG_FILE, "r");
    if (!f) {
        fprintf(stderr, "[MODBUS] load_config: fopen(%s) failed: %s\n",
                CONFIG_FILE, strerror(errno));
        return;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0 || sz > 512 * 1024) { fclose(f); return; }
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    buf[rd] = 0;
    fclose(f);

    struct json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root) json_object_put(root);
        fprintf(stderr, "[MODBUS] load_config: invalid JSON\n");
        return;
    }

    /* connection */
    struct json_object *conn = NULL;
    if (json_object_object_get_ex(root, "connection", &conn) &&
        json_object_is_type(conn, json_type_object)) {
        const char *xp = json_get_str(conn, "transport", "tcp");
        modbus_conn.xport = (strcmp(xp, "rtu") == 0) ? MB_XPORT_RTU : MB_XPORT_TCP;

        const char *ip = json_get_str(conn, "ip", "");
        strncpy(modbus_conn.ip_address, ip, MODBUS_MAX_IP_LEN - 1);
        modbus_conn.ip_address[MODBUS_MAX_IP_LEN - 1] = '\0';
        modbus_conn.port    = (uint16_t)json_get_int(conn, "port", MODBUS_DEFAULT_PORT);

        const char *sp = json_get_str(conn, "serialPort", "");
        strncpy(modbus_conn.serial_port, sp, MODBUS_MAX_SERIAL_LEN - 1);
        modbus_conn.serial_port[MODBUS_MAX_SERIAL_LEN - 1] = '\0';
        modbus_conn.baud    = (uint32_t)json_get_int(conn, "baud", 9600);
        const char *par = json_get_str(conn, "parity", "N");
        modbus_conn.parity    = (par[0] == 'E' || par[0] == 'O') ? par[0] : 'N';
        modbus_conn.data_bits = (uint8_t)json_get_int(conn, "dataBits", 8);
        modbus_conn.stop_bits = (uint8_t)json_get_int(conn, "stopBits", 1);

        modbus_conn.poll_ms = (uint32_t)json_get_int(conn, "pollMs", MODBUS_DEFAULT_POLL_MS);
        modbus_conn.enabled = json_get_bool(conn, "enabled", false);
    }

    /* reads */
    struct json_object *reads = NULL;
    if (json_object_object_get_ex(root, "reads", &reads) &&
        json_object_is_type(reads, json_type_array)) {
        size_t n = json_object_array_length(reads);
        for (size_t i = 0; i < n && modbus_read_n < MODBUS_MAX_READS; i++) {
            struct json_object *e = json_object_array_get_idx(reads, i);
            if (!json_object_is_type(e, json_type_object))
                continue;
            int okf = 0, okd = 0;
            mb_fn_t    fn = fn_from_str(json_get_str(e, "fn", NULL), &okf);
            mb_dtype_t dt = dtype_from_str(json_get_str(e, "dataType", NULL), &okd);
            if (!okf || !okd)
                continue;  /* skip malformed entry */

            mb_read_t *r = &modbus_reads[modbus_read_n];
            memset(r, 0, sizeof(*r));
            const char *nm = json_get_str(e, "name", "");
            strncpy(r->name, nm, MODBUS_MAX_NAME - 1);
            r->name[MODBUS_MAX_NAME - 1] = '\0';
            r->enabled      = json_get_bool(e, "enabled", true);
            r->unit_id      = (uint8_t)json_get_int(e, "unitId", 1);
            r->fn           = fn;
            r->address      = (uint16_t)json_get_int(e, "address", 0);
            r->dtype        = dt;
            r->quantity     = (uint16_t)json_get_int(e, "quantity", 1);
            if (r->quantity < 1) r->quantity = 1;
            bool ws = false, bs = false;
            wordorder_from_str(json_get_str(e, "wordOrder", "ABCD"), &ws, &bs);
            r->word_swap    = ws;
            r->byte_swap    = bs;
            int bi = json_get_int(e, "bit", 0);
            r->bit_index    = (uint8_t)(bi < 0 ? 0 : (bi > 15 ? 15 : bi));
            int sl = json_get_int(e, "length", 0);
            if (sl < 0) sl = 0;
            if (sl > MODBUS_MAX_STR_CHARS) sl = MODBUS_MAX_STR_CHARS;
            r->str_len      = (uint16_t)sl;
            struct json_object *mj = NULL;
            r->multiplier   = json_object_object_get_ex(e, "multiplier", &mj)
                                  ? json_object_get_double(mj) : 1.0;
            r->pool_address = (uint16_t)json_get_int(e, "poolAddress", MDCU_RNG_R_BASE);
            modbus_read_n++;
        }
    }
    json_object_put(root);

    if (modbus_conn.xport == MB_XPORT_RTU)
        fprintf(stderr, "[MODBUS] load_config: rtu dev='%s' %u %c%u%u poll=%ums en=%d reads=%d\n",
                modbus_conn.serial_port, modbus_conn.baud, modbus_conn.parity,
                modbus_conn.data_bits, modbus_conn.stop_bits, modbus_conn.poll_ms,
                modbus_conn.enabled, modbus_read_n);
    else
        fprintf(stderr, "[MODBUS] load_config: tcp ip='%s' port=%u poll=%ums en=%d reads=%d\n",
                modbus_conn.ip_address, modbus_conn.port, modbus_conn.poll_ms,
                modbus_conn.enabled, modbus_read_n);
}

/**********************
 *   LIFECYCLE
 **********************/
int mb_init(void)
{
    mb_load_config();
    modbus_ctx = NULL;
    memset(&modbus_data, 0, sizeof(modbus_data));
    mb_publish_status();  /* zeroed counters + disconnected, enabled=cfg */
    return 0;
}

void mb_deinit(void)
{
    mb_disconnect();
}
