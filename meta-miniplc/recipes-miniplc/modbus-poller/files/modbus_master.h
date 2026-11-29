/**
 * @file modbus_master.h
 * Modbus master: one connection (TCP or RTU) and a list of readings, each stored
 * in its tag (mdcu_tag.h). Runs in modbus-poller.
 *
 * Names use the mb_ prefix so they do not collide with libmodbus, which is only
 * included by libmodbus_bridge.c.
 */

#ifndef _MODBUS_MASTER_H_
#define _MODBUS_MASTER_H_

#include "modbus_config.h"

void mb_init(void);          /* load MODBUS_CONFIG_FILE */
void mb_deinit(void);
void mb_heartbeat(void);     /* refresh MDCU_SYS_MBM_ALIVE_SEC */
void mb_poll_all(void);      /* connect if needed and poll, at the poll interval */

#endif /* _MODBUS_MASTER_H_ */
