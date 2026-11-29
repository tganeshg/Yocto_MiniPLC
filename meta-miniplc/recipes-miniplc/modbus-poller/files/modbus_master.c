/**
 * @file modbus_master.c
 * Modbus master, see modbus_master.h. The pool holds every value low word first
 * (strings low byte first), whatever byte order the device uses.
 *
 * Errors: an exception answer only affects its own reading. A unit that does not
 * answer is skipped for the rest of the cycle, so that it costs one timeout and
 * not one per reading. A broken connection is re-opened once, on the spot.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <mdcu_pool.h>
#include <mdcu_regmap.h>
#include <mdcu_tag.h>

#include "driver_main.h"
#include "libmodbus_bridge.h"
#include "modbus_master.h"

#define REPLY_TIMEOUT_SEC  2
#define RECONNECT_MS       5000     /* pause after a failed connect */

static mb_conn_t     conn;
static mb_read_t     reads[MODBUS_MAX_READS];
static int           read_n;
static modbus_data_t data;
static void         *ctx;
static int           cur_unit = -1;            /* unit set on ctx */
static uint64_t      next_poll_ms, next_connect_ms;
static int           last_err[MODBUS_MAX_READS]; /* to log changes only */

static mdcu_tag_ref_t tag[MODBUS_MAX_READS];
static bool           has_tag[MODBUS_MAX_READS];
static uint32_t       tag_gen;
static bool           tag_bound;

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ===== status and tags ================================================= */

void mb_heartbeat(void)
{
    uint32_t s = (uint32_t)(now_ms() / 1000u);
    (void)mdcu_set_u32(MDCU_SYS_MBM_ALIVE_SEC, s ? s : 1u);   /* 0 = stopped */
}

static void publish_status(void)
{
    uint16_t flags = 0;
    if (conn.connected) flags |= MDCU_SYS_MBM_FLAG_CONNECTED;
    if (conn.enabled)   flags |= MDCU_SYS_MBM_FLAG_ENABLED;
    (void)mdcu_set_u16(MDCU_SYS_MBM_FLAGS,       flags);
    (void)mdcu_set_u32(MDCU_SYS_MBM_ERRORS,      data.error_count);
    (void)mdcu_set_u32(MDCU_SYS_MBM_SUCCESS,     data.success_count);
    (void)mdcu_set_u32(MDCU_SYS_MBM_LASTUPD_SEC, data.last_update_time);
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
        const mb_read_t *e = &reads[i];
        has_tag[i] = false;
        if (!e->enabled)
            continue;
        want++;
        if (mdcu_tag_match("modbus", mbc_origin(&conn, e), e->pool_address,
                           (mdcu_tag_type_t)mb_tag_type(e->dtype), from, &tag[i]) == 0) {
            has_tag[i] = true;
            from = tag[i].slot + 1;
            found++;
        }
    }
    tag_gen = g;
    tag_bound = true;
    if (g != 0 && want > 0)
        fprintf(stderr, "[MODBUS] %d of %d readings have a tag (table %u)\n", found, want, g);
}

static void fail_tag(int i, mdcu_reason_t why)
{
    data.error_count++;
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

/* Without any tag table (plc-firmware never ran since boot) the plain registers
 * are written. With one, a reading that has no tag is not stored: its address
 * may belong to another tag now. */
static void store(int i, const uint16_t *w, uint32_t n)
{
    if (has_tag[i] && mdcu_tag_write(&tag[i], w, n) != 0 && errno == ESTALE) {
        tag_bound = false;                   /* republished a moment ago */
        bind_tags();
        if (has_tag[i])
            (void)mdcu_tag_write(&tag[i], w, n);
    } else if (!has_tag[i] && tag_gen == 0) {
        (void)mdcu_write_block(reads[i].pool_address, w, n);
    }
}

/* ===== connection ====================================================== */

static void disconnect(void)
{
    if (ctx) {
        lmb_close(ctx);
        lmb_free(ctx);
        ctx = NULL;
    }
    cur_unit = -1;
    conn.connected = false;
}

/* Open the link. 0, or -1 with errno. */
static int open_link(void)
{
    disconnect();
    if (conn.xport == MB_XPORT_RTU)
        ctx = conn.serial_port[0] ? lmb_new_rtu(conn.serial_port, (int)conn.baud, conn.parity,
                                                conn.data_bits, conn.stop_bits) : NULL;
    else
        ctx = conn.ip_address[0] ? lmb_new_tcp(conn.ip_address, conn.port) : NULL;
    if (!ctx) {
        errno = EINVAL;
        return -1;
    }
    lmb_set_response_timeout(ctx, REPLY_TIMEOUT_SEC, 0);
    if (lmb_connect(ctx) == -1) {
        int e = errno;
        disconnect();
        errno = e;
        return -1;
    }
    conn.connected = true;
    return 0;
}

static int connect_device(void)
{
    char to[64];
    if (conn.xport == MB_XPORT_RTU)
        snprintf(to, sizeof(to), "%s @%u %c%u%u", conn.serial_port, (unsigned)conn.baud,
                 conn.parity, conn.data_bits, conn.stop_bits);
    else
        snprintf(to, sizeof(to), "%s:%u", conn.ip_address, conn.port);
    if (open_link() != 0) {
        fprintf(stderr, "[MODBUS] connect to %s failed: %s\n", to, lmb_strerror(errno));
        return -1;
    }
    printf("[MODBUS] Connected to %s\n", to);
    return 0;
}

/* ===== reading ========================================================= */

static uint16_t swap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }

/* Read one entry into w, in pool layout. Returns the number of words, or -1 with
 * errno. */
static int read_entry(const mb_read_t *e, uint16_t w[MODBUS_MAX_XFER_BITS])
{
    if (cur_unit != e->unit_id) {
        if (lmb_set_slave(ctx, e->unit_id) != 0) return -1;
        cur_unit = e->unit_id;
    }

    if (mb_fn_is_bit(e->fn)) {
        uint8_t bits[MODBUS_MAX_XFER_BITS];
        int rc = e->fn == MB_FN_COIL ? lmb_read_bits(ctx, e->address, e->quantity, bits)
                                     : lmb_read_input_bits(ctx, e->address, e->quantity, bits);
        if (rc == -1) return -1;
        for (int i = 0; i < e->quantity; i++) w[i] = bits[i] ? 1 : 0;
        return e->quantity;
    }

    int per = mb_elem_regs(e), total = per * e->quantity;
    uint16_t raw[MODBUS_MAX_XFER_REGS];
    int rc = e->fn == MB_FN_INPUT ? lmb_read_input_registers(ctx, e->address, total, raw)
                                  : lmb_read_registers(ctx, e->address, total, raw);
    if (rc == -1) return -1;

    for (int i = 0; i < total; i++)
        if (e->byte_swap) raw[i] = swap16(raw[i]);

    if (e->dtype == MB_DT_BOOL) {
        for (int i = 0; i < total; i++) w[i] = (raw[i] >> e->bit_index) & 1u;
    } else if (e->dtype == MB_DT_STR) {
        for (int i = 0; i < total; i++) w[i] = swap16(raw[i]);   /* first char in the low byte */
    } else {
        for (int i = 0; i < total; i += per)
            for (int j = 0; j < per; j++)
                w[i + j] = raw[i + (e->word_swap ? j : per - 1 - j)];
    }
    return total;
}

static void log_change(int i, int err)
{
    if (err == last_err[i]) return;
    const char *nm = reads[i].name[0] ? reads[i].name : "(unnamed)";
    if (err) fprintf(stderr, "[MODBUS] read '%s' failed: %s\n", nm, lmb_strerror(err));
    else     printf("[MODBUS] read '%s' ok\n", nm);
    last_err[i] = err;
}

void mb_poll_all(void)
{
    if (!conn.enabled)
        return;

    bind_tags();
    uint64_t now = now_ms();
    if (now < next_poll_ms)
        return;
    if (!ctx) {
        if (now < next_connect_ms)
            return;
        if (connect_device() != 0) {
            fail_from(0);
            next_connect_ms = now_ms() + RECONNECT_MS;
            publish_status();
            return;
        }
    }
    next_poll_ms = now + conn.poll_ms;

    bool silent[256] = { false };       /* units that did not answer this cycle */
    bool any_ok = false, any_reply = false, tried = false;
    static uint16_t w[MODBUS_MAX_XFER_BITS];

    for (int i = 0; i < read_n && !driver_stop; i++) {
        const mb_read_t *e = &reads[i];
        if (!e->enabled)
            continue;
        if (silent[e->unit_id]) {
            fail_tag(i, MDCU_R_NO_CONNECTION);
            continue;
        }
        mb_heartbeat();                 /* a slow device must not look like a dead poller */
        tried = true;

        int n = read_entry(e, w), err = n < 0 ? errno : 0;
        lmb_err_t kind = err ? lmb_error_kind(err) : LMB_ERR_REFUSED;
        if (err && kind == LMB_ERR_LINK) {
            /* Often just an idle connection the device closed: try once more. */
            if (open_link() != 0) {
                fprintf(stderr, "[MODBUS] connection lost: %s\n", lmb_strerror(err));
                fail_from(i);
                next_connect_ms = now_ms() + RECONNECT_MS;
                publish_status();
                return;
            }
            n = read_entry(e, w);
            err = n < 0 ? errno : 0;
            kind = err ? lmb_error_kind(err) : LMB_ERR_REFUSED;
        }
        log_change(i, err);

        if (!err) {
            store(i, w, (uint32_t)n);
            data.success_count++;
            any_ok = any_reply = true;
            continue;
        }
        if (kind == LMB_ERR_REFUSED) {
            fail_tag(i, MDCU_R_REJECTED);
            any_reply = true;
            continue;
        }
        fail_tag(i, MDCU_R_NO_CONNECTION);
        if (kind == LMB_ERR_NO_UNIT) {
            silent[e->unit_id] = true;
            any_reply = true;           /* the gateway itself is alive */
            continue;
        }
        if (kind == LMB_ERR_TIMEOUT)
            silent[e->unit_id] = true;
        /* A late answer must not be taken for the next one's. */
        if (open_link() != 0) {
            fail_from(i + 1);
            next_connect_ms = now_ms() + RECONNECT_MS;
            publish_status();
            return;
        }
    }

    if (tried && !any_reply && !driver_stop) {
        /* Connected, but nobody answers. */
        disconnect();
        next_connect_ms = now_ms() + RECONNECT_MS;
    }
    if (any_ok)
        data.last_update_time = (uint32_t)time(NULL);
    publish_status();
}

/* ===== lifecycle ======================================================= */

void mb_init(void)
{
    (void)mbc_load(MODBUS_CONFIG_FILE, &conn, reads, MODBUS_MAX_READS, &read_n);
    fprintf(stderr, "[MODBUS] load_config: %s poll=%ums en=%d reads=%d\n",
            conn.xport == MB_XPORT_RTU ? conn.serial_port : conn.ip_address,
            (unsigned)conn.poll_ms, conn.enabled, read_n);
    publish_status();
}

void mb_deinit(void)
{
    disconnect();
    publish_status();
    (void)mdcu_set_u32(MDCU_SYS_MBM_ALIVE_SEC, 0);
}
