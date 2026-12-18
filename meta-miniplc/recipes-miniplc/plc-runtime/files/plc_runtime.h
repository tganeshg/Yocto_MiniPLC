/* plc-runtime worker, shared between its threads. */
#ifndef PLC_RUNTIME_H
#define PLC_RUNTIME_H

#include "plc_exec.h"
#include "plc_shm.h"

#include <signal.h>

#define EXIT_WATCHDOG 10           /* worker exit code: the scan thread hung */

typedef struct { plc_cell_t v; uint32_t good; } rt_in_t;

/* Lock-free hand-over of the newest buffer between one writer and one reader
 * (triple buffer): mid = index in bits 0-1, bit 2 = new. */
typedef struct { _Atomic uint32_t mid; uint32_t w, r; } rt_swap_t;

/* One loaded program. Replaced as a whole. */
typedef struct {
    plc_exec_t x;
    rt_in_t    in[3][PLC_MAX_BINDS];   /* exchange -> scan */
    plc_cell_t out[3][PLC_MAX_BINDS];  /* scan -> exchange */
    rt_swap_t  sin, sout;
    plc_move_t *moves;                 /* from the program before */
    uint32_t   n_moves;
    uint32_t   do_mask;
} rt_prog_t;

/* A value for one PLC variable from outside (design 05 §7: Screens on the display).
 * One at a time: control fills it and raises set_req; the scan takes it at the start
 * of its next cycle, keeps the old value and sets set_done = set_req. p = NULL after: the
 * program was changed in between and nothing was written. */
typedef struct {
    const rt_prog_t *p;
    uint16_t   cell;
    plc_cell_t v, old;
} rt_set_t;

typedef struct {
    plc_shm_t *shm;
    _Atomic(rt_prog_t *) cur;          /* set by the scan thread only */
    _Atomic(rt_prog_t *) pending;      /* set by control, taken by scan */
    _Atomic(rt_prog_t *) retired;      /* set by scan, freed by control */
    _Atomic uint32_t state;            /* plc_state_t, set by scan */
    _Atomic uint32_t want;             /* plc_state_t asked for by control */
    _Atomic uint32_t want_reset, clear_stats;
    _Atomic uint32_t exchanges;        /* counts passes of the exchange thread */
    rt_set_t         set;              /* see rt_set_t */
    _Atomic uint32_t set_req, set_done;
    _Atomic int64_t  beat_ns;
    _Atomic uint32_t di, dout;
    _Atomic uint32_t cycle_us;
    bool gpio_ok, realtime;
    plc_fault_t start_fault;
} rt_t;

extern rt_t rt;
extern volatile sig_atomic_t rt_quit;

int64_t rt_now_ns(void);
/* swap helpers: writer fills buf[w] then publishes; reader takes the newest */
void     rt_publish(rt_swap_t *s);
uint32_t rt_take(rt_swap_t *s);

void *rt_scan_thread(void *arg);
void *rt_monitor_thread(void *arg);
void *rt_exchange_thread(void *arg);
void  rt_exchange_fill(rt_prog_t *p);  /* first input image of a new program */
void  rt_exchange_init(void);
int   rt_control(void);                /* runs until rt_quit */
/* Load and hand a program to the scan thread. 0, or -1 and err. */
int   rt_apply(const char *path, char *err, size_t n);

#endif
