/**
 * @file modbus.h
 * Modbus TCP Master wrapper API.
 *
 * The master owns a single slave connection plus a list of "read" entries.
 * Each read entry names a function (coil / discrete / input / holding), a
 * starting address, a data type, a quantity, a 32-bit word order and a target
 * pool address. On every poll the master fetches each enabled entry and mirrors
 * the raw words into the unified register pool at the entry's pool address so
 * every other consumer (HMI, REST API, ladder VM, web UI) sees one source of
 * truth. The `multiplier` is display-only metadata; the pool stores raw words.
 *
 * The config is a JSON document shared with the firmware REST server, which
 * owns writes (POST /api/config/modbus/master). The HMI reads it on start.
 *
 * NOTE: Functions use the `mb_` prefix (not `modbus_`) so they do not collide
 * with the symbols exported by libmodbus (modbus_connect, modbus_read_registers,
 * etc.). The bridge in libmodbus_bridge.c calls libmodbus by its real names.
 */

#ifndef _MODBUS_H_
#define _MODBUS_H_

#include <stdint.h>
#include <stdbool.h>

/*********************
 *      DEFINES
 *********************/
#define MODBUS_MAX_IP_LEN        16
#define MODBUS_MAX_SERIAL_LEN    32
#define MODBUS_MAX_READS         64
#define MODBUS_MAX_NAME          40
#define MODBUS_DEFAULT_PORT      502
#define MODBUS_DEFAULT_POLL_MS   1000
/* Largest single Modbus transfer we accept: 125 registers or 2000 bits. */
#define MODBUS_MAX_XFER_REGS     125
#define MODBUS_MAX_XFER_BITS     2000
/* Longest string element, in characters (2 chars per register). */
#define MODBUS_MAX_STR_CHARS     250

/**********************
 *      TYPEDEFS
 **********************/
typedef enum {
    MB_FN_COIL = 0,   /* FC01 read coils (R/W bit)          */
    MB_FN_DISCRETE,   /* FC02 read discrete inputs (R bit)  */
    MB_FN_INPUT,      /* FC04 read input registers (R 16b)  */
    MB_FN_HOLDING     /* FC03 read holding registers (RW16) */
} mb_fn_t;

typedef enum {
    MB_DT_BOOL = 0,   /* 1 reg / 1 bit  */
    MB_DT_U16,        /* 1 reg  */
    MB_DT_I16,        /* 1 reg  */
    MB_DT_U32,        /* 2 regs */
    MB_DT_I32,        /* 2 regs */
    MB_DT_U64,        /* 4 regs */
    MB_DT_I64,        /* 4 regs */
    MB_DT_F32,        /* 2 regs */
    MB_DT_F64,        /* 4 regs */
    MB_DT_STR         /* ceil(len/2) regs */
} mb_dtype_t;

/* One poll entry.
 *
 * word_swap / byte_swap together encode the four byte orderings, all relative
 * to the canonical ABCD (big-endian, hi-word/hi-byte first) form stored in the
 * pool:  ABCD=(0,0)  BADC=(0,1)  CDAB=(1,0)  DCBA=(1,1). */
typedef struct {
    char       name[MODBUS_MAX_NAME];
    bool       enabled;
    uint8_t    unit_id;       /* per-entry slave id (0-247)              */
    mb_fn_t    fn;
    uint16_t   address;       /* starting register/bit address           */
    mb_dtype_t dtype;
    uint16_t   quantity;      /* number of elements (registers: *regs)   */
    bool       word_swap;     /* reverse 16-bit words within an element  */
    bool       byte_swap;     /* swap the two bytes within each word      */
    uint8_t    bit_index;     /* bool on a register table: which bit 0-15 */
    uint16_t   str_len;       /* string length in chars (dtype MB_DT_STR) */
    double     multiplier;    /* display-only metadata (pool stays raw)  */
    uint16_t   pool_address;  /* pool slot where raw words are mirrored   */
} mb_read_t;

typedef enum {
    MB_XPORT_TCP = 0,   /* Modbus TCP over sockets       */
    MB_XPORT_RTU        /* Modbus RTU over a serial line */
} mb_xport_t;

/* Slave connection. */
typedef struct {
    mb_xport_t xport;
    /* TCP */
    char     ip_address[MODBUS_MAX_IP_LEN];
    uint16_t port;
    /* RTU */
    char     serial_port[MODBUS_MAX_SERIAL_LEN];
    uint32_t baud;
    char     parity;          /* 'N' | 'E' | 'O' */
    uint8_t  data_bits;       /* 7 | 8 */
    uint8_t  stop_bits;       /* 1 | 2 */
    /* common */
    uint32_t poll_ms;
    bool     enabled;
    bool     connected;       /* runtime */
} mb_conn_t;

/* Aggregate runtime counters (published into the SYS pool for the REST API). */
typedef struct {
    uint32_t last_update_time;
    uint32_t error_count;
    uint32_t success_count;
} modbus_data_t;

/**********************
 * GLOBAL PROTOTYPES
 **********************/
int      mb_init(void);
void     mb_deinit(void);
void     mb_load_config(void);

int      mb_get_conn(mb_conn_t *out);
int      mb_read_count(void);
int      mb_get_read(int idx, mb_read_t *out);
int      mb_get_data(modbus_data_t *out);
bool     mb_is_connected(void);

uint32_t mb_poll_interval_ms(void);
/* Connect if needed, then poll every enabled read entry and mirror the raw
 * words into the pool. Safe to call on a cadence; no-op when disabled. */
void     mb_poll_all(void);

/* Helpers shared with UI code. */
int      mb_dtype_regs(mb_dtype_t dt);
const char *mb_fn_label(mb_fn_t fn);

#endif /* _MODBUS_H_ */
