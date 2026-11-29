/**
 * @file modbus_view.h
 * Read-only view of the Modbus master for the HMI: settings from the config file,
 * live status and values from the register pool. The polling itself is done by
 * the modbus-poller process; nothing here talks to a device.
 */

#ifndef _MODBUS_VIEW_H_
#define _MODBUS_VIEW_H_

#include <mdcu_tag.h>

#include "modbus_config.h"

int  mv_get_conn(mb_conn_t *out);       /* `connected` comes from the pool */
int  mv_read_count(void);
int  mv_get_read(int idx, mb_read_t *out);
int  mv_get_data(modbus_data_t *out);
bool mv_poller_running(void);
bool mv_is_connected(void);             /* link up and poller running */
/* The tag of reading idx (value, unit and quality come from it). -1 if none. */
int  mv_get_tag(int idx, mdcu_tag_ref_t *out);

#endif /* _MODBUS_VIEW_H_ */
