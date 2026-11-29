/**
 * @file dlms_master.h
 * DLMS/COSEM master (client) poller API -- the Gurux-linked part, built only
 * into the standalone dlms-poller process (GPL-2.0, isolated from the HMI).
 *
 * The poller connects to one meter, polls its read list, mirrors each value
 * into the shared register pool (pool-native layout, low word first) and
 * publishes live status + the meter id into the SYS pool slots MDCU_SYS_DLM_*.
 * The HMI never links this; it reads the config file + the pool (dlms_view).
 *
 * Config structs/enums live in dlms_config.h.  Public names use the dlc_
 * prefix because Gurux already owns the dlms_, cl_, svr_ and var_ prefixes;
 * only dlms_gurux_bridge.c includes Gurux headers.
 */

#ifndef _DLMS_MASTER_H_
#define _DLMS_MASTER_H_

#include "dlms_config.h"

/* Lifecycle. dlc_init() loads DLC_CONFIG_FILE via dlc_config_load(). */
int      dlc_init(void);
void     dlc_deinit(void);
/* Refresh the liveness stamp (MDCU_SYS_DLM_ALIVE_SEC). Call at least every few
 * seconds; dlc_poll_all() also does so around each meter exchange. */
void     dlc_heartbeat(void);
void     dlc_load_config(void);

/* Install a config directly (used by dlc_load_config and by the host test). */
void     dlc_set_config(const dlc_conn_t *conn, const dlc_read_t *reads, int n);

/* Connect if needed and poll every enabled entry, honouring poll_ms.
 * Safe to call on any cadence; no-op when disabled. */
void     dlc_poll_all(void);

int      dlc_get_conn(dlc_conn_t *out);
int      dlc_read_count(void);
int      dlc_get_read(int idx, dlc_read_t *out);
int      dlc_get_data(dlc_data_t *out);
bool     dlc_is_connected(void);
int      dlc_get_last_value(int idx, double *out);

uint32_t dlc_poll_interval_ms(void);

#endif /* _DLMS_MASTER_H_ */
