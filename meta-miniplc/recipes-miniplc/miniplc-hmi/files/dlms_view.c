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

#include "dlms_origin.h"
#include "dlms_view.h"

static dlc_conn_t   cfg_conn;
static dlc_read_t   cfg_reads[DLC_MAX_READS];
static int          cfg_n;
static int          loaded;
static struct stat  cfg_stat;

void dv_refresh(void)
{
    struct stat st;
    if (stat(DLC_CONFIG_FILE, &st) != 0)
        memset(&st, 0, sizeof(st));
    if (loaded && st.st_ino == cfg_stat.st_ino && st.st_size == cfg_stat.st_size &&
        st.st_mtim.tv_sec == cfg_stat.st_mtim.tv_sec && st.st_mtim.tv_nsec == cfg_stat.st_mtim.tv_nsec)
        return;                       /* unchanged */
    (void)dlc_config_load(DLC_CONFIG_FILE, &cfg_conn, cfg_reads, DLC_MAX_READS, &cfg_n);
    cfg_stat = st;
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

int dv_get_tag(int idx, mdcu_tag_ref_t *out)
{
    static const mdcu_tag_type_t type[] = { MDCU_TT_U16, MDCU_TT_I16, MDCU_TT_U32, MDCU_TT_I32,
                                            MDCU_TT_U64, MDCU_TT_I64, MDCU_TT_F32, MDCU_TT_F64 };
    dv_refresh();
    if (!out || idx < 0 || idx >= cfg_n) return -1;
    const dlc_read_t *r = &cfg_reads[idx];
    uint32_t o = dlc_origin(cfg_conn.ip_address, cfg_conn.port, cfg_conn.client_address,
                            (unsigned)cfg_conn.server_address, r->obis, r->attribute,
                            r->obj_type == DLC_OBJ_DATA);
    return mdcu_tag_match("dlms", o, r->pool_address, type[r->dtype], 0, out);
}
