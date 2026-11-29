/**
 * @file dlms_view.h
 * Read-only view of the DLMS/COSEM master for the HMI.
 *
 * The DLMS poller runs in its own process (dlms-poller), which is the only
 * thing that links Gurux (GPL-2.0). The HMI must NOT link Gurux, so it shows
 * DLMS state by reading the config file (/etc/plc/dlms_master.json) plus the
 * shared register pool (values + status + meter id). This module provides that,
 * with the same struct shapes the poller uses (dlms_config.h).
 *
 * Nothing here contacts a meter or links Gurux -- it only parses JSON and reads
 * the pool. Call dv_refresh() before a batch of reads to pick up config edits.
 */

#ifndef _DLMS_VIEW_H_
#define _DLMS_VIEW_H_

#include "dlms_config.h"

/* Re-read the config file if it changed since last time (cheap; mtime-gated). */
void dv_refresh(void);

/* Connection summary: target + enabled from the config file, `connected` from
 * the pool status flag the poller publishes. */
int  dv_get_conn(dlc_conn_t *out);

int  dv_read_count(void);
int  dv_get_read(int idx, dlc_read_t *out);

/* meter id + counters, all from the pool SYS slots. */
int  dv_get_data(dlc_data_t *out);

/* Is the dlms-poller process refreshing its liveness stamp? */
bool dv_poller_running(void);

/* Link up AND poller running (a dead poller can't clear its own flag). */
bool dv_is_connected(void);

/* Latest raw (unscaled) value for read idx, decoded from the pool by its
 * dtype. Returns 0 on success, -1 if idx is invalid or the link is down. */
int  dv_get_last_value(int idx, double *out);

#endif /* _DLMS_VIEW_H_ */
