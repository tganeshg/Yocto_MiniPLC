/**
 * @file modbus_config.h
 * Modbus master settings: types and JSON loader, shared by modbus-poller (which
 * acts on them), plc-firmware (which builds the tags) and the HMI's modbus_view.
 * No libmodbus and no LVGL here.
 *
 * The document lives at /etc/plc/modbus_master.json and is written by the
 * firmware REST server. All three use this one parser, so they always agree on
 * which readings exist and how large they are.
 */

#ifndef _MODBUS_CONFIG_H_
#define _MODBUS_CONFIG_H_

#include <stdbool.h>
#include <stdint.h>

#define MODBUS_CONFIG_FILE       "/etc/plc/modbus_master.json"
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

/* One poll entry. word_swap / byte_swap describe the device's byte order,
 * relative to ABCD (high word and high byte first):
 *   ABCD=(0,0)  BADC=(0,1)  CDAB=(1,0)  DCBA=(1,1)
 * The pool always holds the value low word first, whatever the device does. */
typedef struct {
    char       name[MODBUS_MAX_NAME];
    bool       enabled;
    uint8_t    unit_id;       /* per-entry slave id (0-247)              */
    mb_fn_t    fn;
    uint16_t   address;       /* starting register/bit address           */
    mb_dtype_t dtype;
    uint16_t   quantity;      /* elements; limited to one transfer       */
    bool       word_swap;
    bool       byte_swap;
    uint8_t    bit_index;     /* bool on a register table: which bit 0-15 */
    uint16_t   str_len;       /* string length in chars (MB_DT_STR)      */
    double     multiplier;
    uint16_t   pool_address;
} mb_read_t;

typedef enum {
    MB_XPORT_TCP = 0,   /* Modbus TCP over sockets       */
    MB_XPORT_RTU        /* Modbus RTU over a serial line */
} mb_xport_t;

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

/* Runtime counters, mirrored in the SYS pool slots MDCU_SYS_MBM_*. */
typedef struct {
    uint32_t last_update_time;
    uint32_t error_count;
    uint32_t success_count;
} modbus_data_t;

struct json_object;

/* Parse a document. Unusable entries are skipped. doc may be NULL (defaults). */
void mbc_parse(struct json_object *doc, mb_conn_t *conn,
               mb_read_t *reads, int max_reads, int *n_out);
/* Same for a file. A missing or damaged file gives a disabled connection and no
 * reads; returns -1 then, else 0. */
int  mbc_load(const char *path, mb_conn_t *conn,
              mb_read_t *reads, int max_reads, int *n_out);

/* What a tag is read from, see mdcu_tag.h. */
uint32_t mbc_origin(const mb_conn_t *c, const mb_read_t *r);

bool mb_fn_is_bit(mb_fn_t fn);
/* Registers of one element (a string is one element). */
int  mb_elem_regs(const mb_read_t *r);
/* mdcu_tag_type_t of a data type. */
int  mb_tag_type(mb_dtype_t dt);
const char *mb_fn_label(mb_fn_t fn);

#endif /* _MODBUS_CONFIG_H_ */
