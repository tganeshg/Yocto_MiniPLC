/*
 * Status and live values of plc-runtime, for plc-firmware (and later the HMI).
 * Shared memory /plc_rt.v1. One writer, the scan thread; readers never block it.
 */
#ifndef PLC_SHM_H
#define PLC_SHM_H

#include "plc_image.h"

#include <stdatomic.h>

#define PLC_SHM_NAME  "/plc_rt.v1"
#define PLC_SHM_MAGIC 0x504C4352U
#define PLC_SOCKET    "/run/plc-runtime.sock"
#define PLC_DIR       "/etc/plc/plc"
#define PLC_IMG_FILE  PLC_DIR "/applied.img"
#define PLC_LATE_BUCKETS 8         /* < 100, 200, 300, 500, 1000, 2000, 5000 us, more */

typedef enum { PLC_STOP = 0, PLC_RUN, PLC_FAULT } plc_state_t;

typedef struct {
    uint32_t state;                /* plc_state_t */
    uint32_t fault;                /* plc_fault_t, kept after a reset as "last fault" */
    char     fault_prog[PLC_NAME_LEN];
    uint32_t fault_line;
    uint32_t image_crc;            /* 0 = no program */
    uint32_t cycle_us;
    uint32_t gpio_ok, realtime;    /* realtime: priority and locked memory granted */
    uint64_t cycles, scans, missed;
    uint32_t scan_us, scan_avg_us, scan_max_us;
    uint32_t late_us, late_max_us;
    uint32_t late_hist[PLC_LATE_BUCKETS];
    uint32_t math_errors;
    uint32_t crashes;
    uint32_t di, dout;             /* bit 0 = io.di1 / io.do1 */
    int64_t  beat_ns;              /* CLOCK_MONOTONIC of the last cycle */
} plc_status_t;

typedef struct {
    uint32_t magic, size;
    _Atomic uint32_t seq;          /* status seqlock: odd while writing */
    plc_status_t st;
    _Atomic uint32_t safe_hold;    /* bit per output, for the supervisor */
    _Atomic uint32_t snap_req;     /* readers add 1 to ask for new values */
    _Atomic uint32_t snap_seq;     /* odd while copying */
    uint32_t snap_crc, snap_n;
    plc_cell_t snap[PLC_MAX_CELLS];
} plc_shm_t;

/* Map it. create: plc-runtime only. NULL on error. */
plc_shm_t *plc_shm_open(bool create);
/* Consistent copy of the status. false if the writer is stuck. */
bool plc_shm_status(plc_shm_t *s, plc_status_t *out);
/* Ask for and wait for (max ~300 ms) current values. Copies n cells from the list.
 * Returns the program's CRC, 0 on failure. */
uint32_t plc_shm_cells(plc_shm_t *s, const uint16_t *cells, plc_cell_t *out, unsigned n);

#endif
