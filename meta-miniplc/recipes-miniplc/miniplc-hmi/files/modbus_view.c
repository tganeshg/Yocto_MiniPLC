/**
 * @file modbus_view.c
 * See modbus_view.h.
 */

#define _GNU_SOURCE
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <mdcu_pool.h>
#include <mdcu_regmap.h>

#include "modbus_view.h"

static mb_conn_t   cfg_conn;
static mb_read_t   cfg_reads[MODBUS_MAX_READS];
static int         cfg_n;
static int         loaded;
static struct stat cfg_stat;

static void refresh(void)
{
    struct stat st;
    if (stat(MODBUS_CONFIG_FILE, &st) != 0)
        memset(&st, 0, sizeof(st));
    if (loaded && st.st_ino == cfg_stat.st_ino && st.st_size == cfg_stat.st_size &&
        st.st_mtim.tv_sec == cfg_stat.st_mtim.tv_sec && st.st_mtim.tv_nsec == cfg_stat.st_mtim.tv_nsec)
        return;
    (void)mbc_load(MODBUS_CONFIG_FILE, &cfg_conn, cfg_reads, MODBUS_MAX_READS, &cfg_n);
    cfg_stat = st;
    loaded = 1;
}

bool mv_poller_running(void)
{
    struct timespec ts;
    uint32_t seen = mdcu_get_u32(MDCU_SYS_MBM_ALIVE_SEC);      /* 0 without a pool */
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return seen != 0 && (uint32_t)ts.tv_sec - seen <= MDCU_SYS_MBM_ALIVE_MAX_SEC;
}

bool mv_is_connected(void)
{
    return mv_poller_running() && (mdcu_get_u16(MDCU_SYS_MBM_FLAGS) & MDCU_SYS_MBM_FLAG_CONNECTED);
}

int mv_get_conn(mb_conn_t *out)
{
    if (!out) return -1;
    refresh();
    *out = cfg_conn;
    out->connected = mv_is_connected();
    return 0;
}

int mv_read_count(void)
{
    refresh();
    return cfg_n;
}

int mv_get_read(int idx, mb_read_t *out)
{
    refresh();
    if (!out || idx < 0 || idx >= cfg_n) return -1;
    *out = cfg_reads[idx];
    return 0;
}

int mv_get_data(modbus_data_t *out)
{
    if (!out) return -1;
    out->error_count      = mdcu_get_u32(MDCU_SYS_MBM_ERRORS);
    out->success_count    = mdcu_get_u32(MDCU_SYS_MBM_SUCCESS);
    out->last_update_time = mdcu_get_u32(MDCU_SYS_MBM_LASTUPD_SEC);
    return 0;
}

int mv_get_value(int idx, mdcu_tag_val_t *out)
{
    refresh();
    if (!out || idx < 0 || idx >= cfg_n) return -1;
    const mb_read_t *r = &cfg_reads[idx];
    mdcu_tag_ref_t ref;
    if (mdcu_tag_match("modbus", mbc_origin(&cfg_conn, r), r->pool_address,
                       (mdcu_tag_type_t)mb_tag_type(r->dtype), 0, &ref) != 0)
        return -1;
    return mdcu_tag_read(&ref, 0, out);
}
