/**
 * @file modbus_poller_main.c
 * Entry point of modbus-poller. It loads /etc/plc/modbus_master.json, polls the
 * devices and stores values (tags) and status in the register pool.
 */

#include "driver_main.h"
#include "modbus_master.h"

static void tick(void)
{
    mb_heartbeat();
    mb_poll_all();           /* limits itself to the poll interval */
}

int main(void)
{
    static const driver_t drv = { "MODBUS", mb_init, tick, mb_deinit };
    return driver_main(&drv);
}
