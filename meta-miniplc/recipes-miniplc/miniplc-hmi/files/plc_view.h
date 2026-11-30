/**
 * @file plc_view.h
 * Read-only view of the PLC for the screens: state and I/O from the tags that
 * plc-runtime writes, names from the applied project file. Nothing here can
 * slow down or stop the PLC.
 */
#ifndef PLC_VIEW_H
#define PLC_VIEW_H

#include <stdbool.h>
#include <stdint.h>

#ifndef PLC_APPLIED_FILE             /* the test uses its own */
#define PLC_APPLIED_FILE "/etc/plc/plc/applied.json"
#endif
#define PV_IO 4

typedef struct {
    bool     alive;                 /* plc-runtime reports; if not, nothing below up to io_ok is valid */
    unsigned state;                 /* 0 stop, 1 run, 2 fault */
    uint32_t scan_us, scan_max_us, late_max_us, missed, math_errors;
    bool     io_ok;                 /* di and dout are fresh */
    uint8_t  di, dout;              /* bit 0 = io.di1 / io.do1 */
    int      programs;              /* enabled programs applied, 0 = none */
    char     program[32];           /* the first of them */
    unsigned cycle_ms, version;
    int64_t  applied;               /* unix time */
} plc_view_t;

void pv_get(plc_view_t *out);

#endif
