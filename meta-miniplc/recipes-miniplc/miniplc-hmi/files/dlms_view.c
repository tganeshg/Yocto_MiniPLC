/**
 * @file dlms_view.c
 * HMI-side read-only view of the DLMS master. Reads the config file (for the
 * target + read list) and the shared pool (for live status, meter id and
 * values). No Gurux, no meter I/O -- see dlms_view.h.
 */

#define _GNU_SOURCE
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <mdcu_pool.h>
#include <mdcu_regmap.h>

#include "dlms_view.h"

static dlc_conn_t   cfg_conn;
static dlc_read_t   cfg_reads[DLC_MAX_READS];
static int          cfg_n;
static int          loaded;
static time_t       cfg_mtime;

void dv_refresh(void)
{
    struct stat st;
    time_t mt = (stat(DLC_CONFIG_FILE, &st) == 0) ? st.st_mtime : 0;
    if (loaded && mt == cfg_mtime)
        return;                       /* unchanged */
    (void)dlc_config_load(DLC_CONFIG_FILE, &cfg_conn, cfg_reads, DLC_MAX_READS, &cfg_n);
    cfg_mtime = mt;
    loaded = 1;
}

bool dv_poller_running(void)
{
    if (!mdcu_pool_is_open())
        return false;
    struct timespec ts;
    uint32_t seen = mdcu_get_u32(MDCU_SYS_DLM_ALIVE_SEC);
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return seen != 0 && (uint32_t)ts.tv_sec - seen <= MDCU_SYS_DLM_ALIVE_MAX_SEC;
}

/* Status flags, or 0 when the poller isn't running to vouch for them. */
static uint16_t dlm_flags(void)
{
    return dv_poller_running() ? mdcu_get_u16(MDCU_SYS_DLM_FLAGS) : 0;
}

int dv_get_conn(dlc_conn_t *out)
{
    if (!out) return -1;
    dv_refresh();
    *out = cfg_conn;
    out->connected = (dlm_flags() & MDCU_SYS_DLM_FLAG_CONNECTED) != 0;
    return 0;
}

int dv_read_count(void)
{
    dv_refresh();
    return cfg_n;
}

int dv_get_read(int idx, dlc_read_t *out)
{
    dv_refresh();
    if (!out || idx < 0 || idx >= cfg_n) return -1;
    *out = cfg_reads[idx];
    return 0;
}

int dv_get_data(dlc_data_t *out)
{
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!mdcu_pool_is_open())
        return 0;
    out->error_count     = mdcu_get_u32(MDCU_SYS_DLM_ERRORS);
    out->success_count   = mdcu_get_u32(MDCU_SYS_DLM_SUCCESS);
    out->last_update_time = mdcu_get_u32(MDCU_SYS_DLM_LASTUPD_SEC);

    /* Unpack the meter id (packed 2 chars/reg, low byte first). */
    uint16_t w[MDCU_SYS_DLM_METERID_REGS];
    if (mdcu_read_block(MDCU_SYS_DLM_METERID, w, MDCU_SYS_DLM_METERID_REGS) == 0) {
        size_t cap = sizeof(w);
        size_t j = 0;
        for (size_t i = 0; i < cap && j < sizeof(out->meter_id) - 1; i++) {
            char c = (i & 1) ? (char)(w[i / 2] >> 8) : (char)(w[i / 2] & 0xFF);
            if (c == '\0') break;
            out->meter_id[j++] = c;
        }
        out->meter_id[j] = '\0';
    }
    return 0;
}

bool dv_is_connected(void)
{
    return (dlm_flags() & MDCU_SYS_DLM_FLAG_CONNECTED) != 0;
}

int dv_get_last_value(int idx, double *out)
{
    dv_refresh();
    if (!out || idx < 0 || idx >= cfg_n) return -1;
    if (!mdcu_pool_is_open())            return -1;
    if (!(dlm_flags() & MDCU_SYS_DLM_FLAG_CONNECTED)) return -1;  /* stale */

    uint32_t r = cfg_reads[idx].pool_address;
    switch (cfg_reads[idx].dtype) {
    case DLC_DT_U16: *out = (double)mdcu_get_u16(r); return 0;
    case DLC_DT_I16: *out = (double)(int16_t)mdcu_get_u16(r); return 0;
    case DLC_DT_U32: *out = (double)mdcu_get_u32(r); return 0;
    case DLC_DT_I32: *out = (double)(int32_t)mdcu_get_u32(r); return 0;
    case DLC_DT_U64: *out = (double)mdcu_get_u64(r); return 0;
    case DLC_DT_I64: *out = (double)(int64_t)mdcu_get_u64(r); return 0;
    case DLC_DT_F32: { uint32_t b = mdcu_get_u32(r); float f; memcpy(&f, &b, 4); *out = (double)f; return 0; }
    case DLC_DT_F64: { uint64_t b = mdcu_get_u64(r); double d; memcpy(&d, &b, 8); *out = d; return 0; }
    default: return -1;
    }
}
