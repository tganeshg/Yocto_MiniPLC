/* A loaded program and its values: used by plc-runtime, the simulator and tests. */
#ifndef PLC_EXEC_H
#define PLC_EXEC_H

#include "plc_image.h"

typedef struct {
    plc_image_t img;
    plc_cell_t *cell;              /* img.hdr.n_cells */
    uint64_t    scans;
    uint32_t    math_errors;
    uint32_t    fault_pc;
} plc_exec_t;

/* Takes over img. 0, or -1 if out of memory (img is freed). */
int  plc_exec_init(plc_exec_t *x, plc_image_t *img);
void plc_exec_free(plc_exec_t *x);
/* Start values; retained variables keep theirs. */
void plc_exec_restart(plc_exec_t *x);
/* All programs that are due. Allocation-free, bounded. */
plc_fault_t plc_exec_scan(plc_exec_t *x, int64_t now_ms);
/* Store an input value, applying the quality policy. */
void plc_exec_input(plc_exec_t *x, const plc_bind_t *b, plc_cell_t v, bool good);

/* Pairs of cells that hold the same variable (name, type, size) in two programs. */
typedef struct { uint16_t from, to, count; } plc_move_t;
/* Returns a malloc'ed list (may be NULL with *n = 0). */
plc_move_t *plc_exec_moves(const plc_image_t *from, const plc_image_t *to, uint32_t *n);
void plc_exec_apply_moves(const plc_cell_t *from, plc_cell_t *to, const plc_move_t *m, uint32_t n);

#endif
