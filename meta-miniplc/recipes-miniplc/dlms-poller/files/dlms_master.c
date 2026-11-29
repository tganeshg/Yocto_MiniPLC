/**
 * @file dlms_master.c
 * DLMS/COSEM master poller. Owns one meter association + a read list, polls it,
 * stores values in its tags (value + quality, see mdcu_tag.h) and publishes
 * status + meter id into the SYS pool slots. All Gurux specifics are behind dlms_gurux_bridge.h.
 * Config comes from dlc_config_load() (dlms_config.c); no Gurux in the parser.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <mdcu_pool.h>
#include <mdcu_regmap.h>
#include <mdcu_tag.h>

#include "dlms_master.h"
#include "dlms_origin.h"
#include "dlms_gurux_bridge.h"

/* Per-reply wait. */
#define DLC_IO_TIMEOUT_MS    1500
/* After a failed connect, wait this long before retrying so a dead meter
 * doesn't cost DLC_IO_TIMEOUT_MS on every tick. */
#define DLC_RECONNECT_MS     10000
/* Logical device name object (IEC 62056-6-2 "COSEM logical device name"). */
#define DLC_LDN_OBIS         "0.0.42.0.0.255"

/**********************
 *  STATE
 **********************/
static dlc_conn_t   conn;
static dlc_read_t   reads[DLC_MAX_READS];
static int          read_n;
static double       last_val[DLC_MAX_READS];
static bool         last_ok[DLC_MAX_READS];
static bool         logged[DLC_MAX_READS];   /* first good read per association */
static dlc_data_t   data;
static gxb_session *session;
static uint64_t     next_poll_ms;
static uint64_t     next_connect_ms;

static mdcu_tag_ref_t tag[DLC_MAX_READS];
static bool           has_tag[DLC_MAX_READS];
static uint32_t       tag_gen;               /* table the handles are from */
static bool           tag_bound;

/**********************
 *  HELPERS
 **********************/
static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

void dlc_heartbeat(void)
{
    if (!mdcu_pool_is_open())
        return;
    uint32_t s = (uint32_t)(now_ms() / 1000u);
    (void)mdcu_set_u32(MDCU_SYS_DLM_ALIVE_SEC, s ? s : 1u);   /* 0 = stopped */
}

/* ---- tags (mdcu_tag.h) ---- */

static mdcu_tag_type_t tag_type(dlc_dtype_t dt)
{
    switch (dt) {
    case DLC_DT_U16: return MDCU_TT_U16;
    case DLC_DT_I16: return MDCU_TT_I16;
    case DLC_DT_U32: return MDCU_TT_U32;
    case DLC_DT_I32: return MDCU_TT_I32;
    case DLC_DT_U64: return MDCU_TT_U64;
    case DLC_DT_I64: return MDCU_TT_I64;
    case DLC_DT_F32: return MDCU_TT_F32;
    default:         return MDCU_TT_F64;
    }
}

/* Find the tag of every reading, again whenever the table was republished. */
static void bind_tags(void)
{
    uint32_t g = mdcu_tag_generation();
    if (tag_bound && g == tag_gen)
        return;
    uint32_t from = 0;
    int found = 0, want = 0;
    for (int i = 0; i < read_n; i++) {
        const dlc_read_t *e = &reads[i];
        has_tag[i] = false;
        if (!e->enabled)
            continue;
        want++;
        uint32_t o = dlc_origin(conn.ip_address, conn.port, conn.client_address,
                                (unsigned)conn.server_address, e->obis, e->attribute,
                                e->obj_type == DLC_OBJ_DATA);
        if (mdcu_tag_match("dlms", o, e->pool_address, tag_type(e->dtype), from, &tag[i]) == 0) {
            has_tag[i] = true;
            from = tag[i].slot + 1;
            found++;
        }
    }
    tag_gen = g;
    tag_bound = true;
    if (g != 0 && want > 0)
        fprintf(stderr, "[DLMS] %d of %d readings have a tag (table %u)\n", found, want, g);
}

static void fail_tag(int i, mdcu_reason_t why)
{
    last_ok[i] = false;
    if (has_tag[i])
        (void)mdcu_tag_fail(&tag[i], why);
}

/* The link is down: readings from `first` on have not been read this time. */
static void fail_from(int first)
{
    for (int i = first; i < read_n; i++)
        if (reads[i].enabled)
            fail_tag(i, MDCU_R_NO_CONNECTION);
}

/* Mirror the meter id (ASCII) into the SYS pool as packed chars, 2/reg low byte
 * first, NUL-padded, so the HMI can show it without linking us. */
static void publish_meter_id(const char *id)
{
    if (!mdcu_pool_is_open())
        return;
    uint16_t w[MDCU_SYS_DLM_METERID_REGS];
    memset(w, 0, sizeof(w));
    size_t cap = sizeof(w);                       /* bytes */
    for (size_t i = 0; id && id[i] && i < cap; i++) {
        uint16_t cur = w[i / 2];
        if (i & 1) cur |= (uint16_t)((unsigned char)id[i] << 8);
        else       cur |= (uint16_t)((unsigned char)id[i]);
        w[i / 2] = cur;
    }
    (void)mdcu_write_block(MDCU_SYS_DLM_METERID, w, MDCU_SYS_DLM_METERID_REGS);
}

static void publish_status(void)
{
    if (!mdcu_pool_is_open())
        return;
    uint16_t flags = 0;
    if (conn.connected) flags |= MDCU_SYS_DLM_FLAG_CONNECTED;
    if (conn.enabled)   flags |= MDCU_SYS_DLM_FLAG_ENABLED;
    (void)mdcu_set_u16(MDCU_SYS_DLM_FLAGS,       flags);
    (void)mdcu_set_u32(MDCU_SYS_DLM_ERRORS,      data.error_count);
    (void)mdcu_set_u32(MDCU_SYS_DLM_SUCCESS,     data.success_count);
    (void)mdcu_set_u32(MDCU_SYS_DLM_LASTUPD_SEC, data.last_update_time);
}

static void disconnect(void)
{
    if (session) {
        gxb_close(session);
        session = NULL;
    }
    conn.connected = false;
    data.meter_id[0] = '\0';
    publish_meter_id("");
    publish_status();
}

static void format_value(const gxb_value_t *v, char *buf, size_t n)
{
    switch (v->kind) {
    case GXB_V_UINT:  snprintf(buf, n, "%" PRIu64, v->u); break;
    case GXB_V_INT:   snprintf(buf, n, "%" PRId64, v->i); break;
    case GXB_V_FLOAT: snprintf(buf, n, "%.6g", v->f);     break;
    case GXB_V_STR:   snprintf(buf, n, "\"%s\"", v->s);   break;
    default:          snprintf(buf, n, "(none)");         break;
    }
}

/* Convert a value to the reading's type, low word first. Integers must fit
 * exactly; floats are rounded for integer types. */
static mdcu_reason_t to_words(const dlc_read_t *e, const gxb_value_t *v, uint16_t w[4])
{
    bool is_f = v->kind == GXB_V_FLOAT, is_u = v->kind == GXB_V_UINT;
    if (!is_f && !is_u && v->kind != GXB_V_INT)
        return MDCU_R_BAD_TYPE;
    if (is_f && !isfinite(v->f))
        return MDCU_R_OUT_OF_RANGE;

    uint64_t bits;
    if (e->dtype == DLC_DT_F32 || e->dtype == DLC_DT_F64) {
        double d = is_f ? v->f : is_u ? (double)v->u : (double)v->i;
        if (e->dtype == DLC_DT_F32) {
            if (fabs(d) > FLT_MAX) return MDCU_R_OUT_OF_RANGE;
            float f = (float)d;
            uint32_t b32;
            memcpy(&b32, &f, sizeof(b32));
            bits = b32;
        } else {
            memcpy(&bits, &d, sizeof(bits));
        }
    } else {
        /* Sign and magnitude, so that the whole of int64 and uint64 fits. */
        bool neg = false;
        uint64_t mag;
        if (is_f) {
            double r = round(v->f);
            neg = r < 0;
            if (fabs(r) >= 18446744073709551616.0) return MDCU_R_OUT_OF_RANGE;
            mag = (uint64_t)fabs(r);
        } else if (is_u) {
            mag = v->u;
        } else {
            neg = v->i < 0;
            mag = neg ? 0 - (uint64_t)v->i : (uint64_t)v->i;
        }
        int width = 16 * dlc_dtype_words(e->dtype);
        bool sgn = e->dtype == DLC_DT_I16 || e->dtype == DLC_DT_I32 || e->dtype == DLC_DT_I64;
        uint64_t max = sgn ? (1ULL << (width - 1)) - 1 + (neg ? 1 : 0)
                           : (width == 64 ? UINT64_MAX : (1ULL << width) - 1);
        if ((neg && !sgn && mag != 0) || mag > max)
            return MDCU_R_OUT_OF_RANGE;
        bits = neg ? 0 - mag : mag;
    }
    for (int i = 0; i < 4; i++)
        w[i] = (uint16_t)(bits >> (16 * i));
    return MDCU_R_NONE;
}

/* Store a value of reading i. Without any tag table (plc-firmware never ran since
 * boot) the plain register is written. With one, a reading that has no tag is not
 * stored: its address may belong to another tag now. */
static void store_words(int i, const uint16_t w[4])
{
    uint32_t n = (uint32_t)dlc_dtype_words(reads[i].dtype);
    if (!mdcu_pool_is_open())
        return;
    if (has_tag[i] && mdcu_tag_write(&tag[i], w, n) != 0 && errno == ESTALE) {
        tag_bound = false;                   /* republished a moment ago */
        bind_tags();
        if (has_tag[i])
            (void)mdcu_tag_write(&tag[i], w, n);
    } else if (!has_tag[i] && tag_gen == 0) {
        (void)mdcu_write_block(reads[i].pool_address, w, n);
    }
}

/**********************
 *  CONNECTION
 **********************/
static int connect_meter(void)
{
    int err = 0;
    session = gxb_open(conn.ip_address, conn.port, conn.client_address,
                       conn.server_address, conn.low_auth ? 1 : 0,
                       conn.password, DLC_IO_TIMEOUT_MS, &err);
    if (!session) {
        fprintf(stderr, "[DLMS] connect to %s:%u failed: %s\n",
                conn.ip_address, conn.port, gxb_strerror(err));
        return -1;
    }
    conn.connected = true;
    memset(logged, 0, sizeof(logged));
    dlc_heartbeat();
    printf("[DLMS] Connected to %s:%u client=%u server=%u\n",
           conn.ip_address, conn.port, conn.client_address,
           (unsigned)conn.server_address);

    /* Best-effort: identify the meter for the HMI. Not required to poll. */
    gxb_value_t v;
    if (gxb_read(session, GXB_OBJ_DATA, DLC_LDN_OBIS, 2, &v) == 0 &&
        v.kind == GXB_V_STR) {
        snprintf(data.meter_id, sizeof(data.meter_id), "%s", v.s);
        publish_meter_id(data.meter_id);
        printf("[DLMS] meter id \"%s\"\n", data.meter_id);
    }
    publish_status();
    return 0;
}

/**********************
 *  POLLING
 **********************/
void dlc_poll_all(void)
{
    if (!conn.enabled) {
        if (conn.connected)
            disconnect();
        return;
    }

    bind_tags();

    uint64_t now = now_ms();
    if (now < next_poll_ms)
        return;

    if (!session) {
        if (now < next_connect_ms)
            return;
        if (connect_meter() != 0) {
            data.error_count++;
            fail_from(0);
            next_connect_ms = now_ms() + DLC_RECONNECT_MS;
            publish_status();
            return;
        }
    }
    next_poll_ms = now_ms() + (conn.poll_ms ? conn.poll_ms : DLC_DEFAULT_POLL_MS);

    int any_ok = 0;
    for (int i = 0; i < read_n; i++) {
        const dlc_read_t *e = &reads[i];
        if (!e->enabled)
            continue;

        dlc_heartbeat();       /* a slow meter must not look like a dead poller */
        gxb_value_t v;
        int rc = gxb_read(session, (int)e->obj_type, e->obis, e->attribute, &v);
        if (rc != 0) {
            data.error_count++;
            fprintf(stderr, "[DLMS] read '%s' (%s) failed: %s\n",
                    e->name, e->obis, gxb_strerror(rc));
            /* A transport failure poisons the association; an application
             * error (e.g. access denied) only affects this entry. */
            if (rc & 0x20000000 /* DLMS_ERROR_TYPE_COMMUNICATION_ERROR */) {
                fail_from(i);
                disconnect();
                next_connect_ms = now_ms() + DLC_RECONNECT_MS;
                return;
            }
            fail_tag(i, MDCU_R_REJECTED);
            continue;
        }
        uint16_t w[4];
        mdcu_reason_t why = to_words(e, &v, w);
        if (why != MDCU_R_NONE) {
            data.error_count++;
            fail_tag(i, why);
            fprintf(stderr, "[DLMS] read '%s' (%s): %s\n", e->name, e->obis,
                    why == MDCU_R_BAD_TYPE ? "value is not numeric" : "value does not fit its data type");
            continue;
        }
        store_words(i, w);
        last_val[i] = (v.kind == GXB_V_FLOAT) ? v.f
                    : (v.kind == GXB_V_UINT)  ? (double)v.u : (double)v.i;
        last_ok[i] = true;
        data.success_count++;
        any_ok = 1;

        if (!logged[i]) {            /* log once per association, not per poll */
            char buf[112];
            format_value(&v, buf, sizeof(buf));
            printf("[DLMS] read %s %s = %s\n", e->name, e->obis, buf);
            logged[i] = true;
        }
    }
    if (any_ok)
        data.last_update_time = (uint32_t)time(NULL);
    publish_status();
}

/**********************
 *  CONFIG / ACCESSORS
 **********************/
void dlc_set_config(const dlc_conn_t *c, const dlc_read_t *r, int n)
{
    disconnect();
    memset(&conn, 0, sizeof(conn));
    if (c)
        conn = *c;
    conn.connected = false;
    if (conn.port == 0)           conn.port = DLC_DEFAULT_PORT;
    if (conn.client_address == 0) conn.client_address = DLC_DEFAULT_CLIENT;
    if (conn.poll_ms == 0)        conn.poll_ms = DLC_DEFAULT_POLL_MS;

    if (n < 0) n = 0;
    if (n > DLC_MAX_READS) n = DLC_MAX_READS;
    read_n = n;
    if (n > 0 && r)
        memcpy(reads, r, (size_t)n * sizeof(reads[0]));
    memset(last_ok, 0, sizeof(last_ok));
    memset(logged, 0, sizeof(logged));
    memset(has_tag, 0, sizeof(has_tag));
    tag_bound = false;
    data.meter_id[0] = '\0';
    next_poll_ms = next_connect_ms = 0;
    publish_meter_id("");
    publish_status();
}

void dlc_load_config(void)
{
    dlc_conn_t c;
    dlc_read_t r[DLC_MAX_READS];
    int n = 0;
    (void)dlc_config_load(DLC_CONFIG_FILE, &c, r, DLC_MAX_READS, &n);
    fprintf(stderr, "[DLMS] load_config: %s:%u client=%u server=%u auth=%s poll=%ums en=%d reads=%d\n",
            c.ip_address, c.port, c.client_address, (unsigned)c.server_address,
            c.low_auth ? "low" : "none", c.poll_ms, c.enabled, n);
    dlc_set_config(&c, r, n);
}

int dlc_init(void)
{
    dlc_load_config();
    return 0;
}

void dlc_deinit(void)
{
    disconnect();
    if (mdcu_pool_is_open())
        (void)mdcu_set_u32(MDCU_SYS_DLM_ALIVE_SEC, 0);
}

int dlc_get_conn(dlc_conn_t *out)
{
    if (!out) return -1;
    *out = conn;
    return 0;
}

int dlc_read_count(void) { return read_n; }

int dlc_get_read(int idx, dlc_read_t *out)
{
    if (!out || idx < 0 || idx >= read_n) return -1;
    *out = reads[idx];
    return 0;
}

int dlc_get_data(dlc_data_t *out)
{
    if (!out) return -1;
    *out = data;
    return 0;
}

bool dlc_is_connected(void)
{
    return conn.connected && session != NULL;
}

int dlc_get_last_value(int idx, double *out)
{
    if (!out || idx < 0 || idx >= read_n || !last_ok[idx]) return -1;
    *out = last_val[idx];
    return 0;
}

uint32_t dlc_poll_interval_ms(void)
{
    return conn.poll_ms ? conn.poll_ms : DLC_DEFAULT_POLL_MS;
}
