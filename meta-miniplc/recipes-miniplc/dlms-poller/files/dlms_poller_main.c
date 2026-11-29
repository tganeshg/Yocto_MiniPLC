/**
 * @file dlms_poller_main.c
 * Entry point of dlms-poller.
 *
 * This is the ONLY binary that links Gurux.DLMS.c (GPL-2.0), kept separate from
 * the MIT HMI so the GPL stays contained. It loads /etc/plc/dlms_master.json,
 * polls the meter and stores values (tags) and status in the register pool. The
 * HMI and the web UI read those -- they never link this process.
 */

#include "driver_main.h"
#include "dlms_master.h"

static void init(void) { (void)dlc_init(); }
static void tick(void)
{
    dlc_heartbeat();
    dlc_poll_all();          /* limits itself to the poll interval */
}

int main(void)
{
    static const driver_t drv = { "DLMS", init, tick, dlc_deinit };
    return driver_main(&drv);
}
