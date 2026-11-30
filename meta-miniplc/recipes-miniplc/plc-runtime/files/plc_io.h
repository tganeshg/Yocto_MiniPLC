/* Digital inputs and outputs. Requested by the supervisor before it forks, so
 * that it can set safe outputs when the worker dies. */
#ifndef PLC_IO_H
#define PLC_IO_H

#include <stdbool.h>
#include <stdint.h>

int      plc_io_open(void);              /* 0, or -1: no I/O available */
int      plc_io_read(uint32_t *di);      /* bits; 0 or -1 */
int      plc_io_write(uint32_t dout);
#endif
