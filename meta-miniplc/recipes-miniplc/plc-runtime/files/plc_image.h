/*
 * Compiled PLC project: what plc-compiler writes and plc-runtime executes.
 * One file, little-endian, protected by a CRC. plc_image_load() checks every
 * number in it, so a damaged or forged file cannot make the VM misbehave.
 */
#ifndef PLC_IMAGE_H
#define PLC_IMAGE_H

#include "plc_vm.h"

#include <stddef.h>

#define PLC_IMG_MAGIC   0x434C5046U      /* "FPLC" */
#define PLC_IMG_VERSION 1U
#define PLC_MAX_PROGS   16U
#define PLC_MAX_BINDS   512U
#define PLC_MAX_SYMS    4096U
#define PLC_NAME_LEN    32
#define PLC_ID_LEN      64
#define PLC_NO_CELL     0xFFFFU
#define PLC_DO_COUNT    4U

typedef enum {
    PLC_T_BOOL = 0, PLC_T_INT, PLC_T_UINT, PLC_T_DINT, PLC_T_UDINT, PLC_T_LINT,
    PLC_T_REAL, PLC_T_LREAL, PLC_T_TIME,
    PLC_T_COUNT
} plc_type_t;
const char *plc_type_name(plc_type_t t);
static inline bool plc_type_is_float(plc_type_t t) { return t == PLC_T_REAL || t == PLC_T_LREAL; }

typedef enum {
    PLC_B_DI = 0,                  /* addr = 0..3 */
    PLC_B_DO,
    PLC_B_TAG_IN,                  /* id, quality, policy */
    PLC_B_TAG_OUT,                 /* plc.* tag, id */
    PLC_B_REG_IN,                  /* addr = pool register */
    PLC_B_REG_OUT,
    PLC_B_KINDS
} plc_bind_kind_t;

typedef struct {
    uint8_t  kind, type;           /* plc_bind_kind_t, plc_type_t */
    uint8_t  substitute;           /* TAG_IN: use subst when not good, else hold */
    uint8_t  _pad;
    uint16_t cell, ok_cell;        /* ok_cell: PLC_NO_CELL if unused */
    uint32_t addr;
    uint32_t _pad2;
    double   subst;
    char     id[PLC_ID_LEN];
} plc_bind_t;

typedef struct {
    char     name[PLC_NAME_LEN];
    uint32_t start;                /* first instruction */
    uint16_t every, phase;         /* runs when scan % every == phase */
} plc_prog_t;

typedef struct {
    char     name[PLC_ID_LEN];     /* "Program.var" or "plc.var" */
    uint16_t cell, count;
    uint8_t  type;                 /* plc_type_t; for an FB instance: PLC_T_COUNT + op */
    uint8_t  retain;
    uint8_t  _pad[2];
} plc_sym_t;

typedef struct {
    uint16_t prog;                 /* index into progs */
    uint16_t line;                 /* ST line or LD rung number, from 1 */
} plc_line_t;

typedef struct {
    uint32_t magic, version, crc;  /* CRC-32 of everything after crc */
    uint32_t size;                 /* whole file */
    uint32_t cycle_us;
    uint32_t n_instr, n_cells, n_progs, n_binds, n_syms;
    uint32_t n_tag_hash;           /* reserved, 0 */
    uint8_t  safe_hold[PLC_DO_COUNT]; /* 1 = keep the output on stop or fault */
} plc_img_hdr_t;

/* In memory. All pointers are into one block. */
typedef struct {
    plc_img_hdr_t      hdr;
    const plc_instr_t *code;       /* n_instr */
    const plc_line_t  *lines;      /* n_instr */
    const plc_cell_t  *init;       /* n_cells */
    const plc_prog_t  *progs;
    const plc_bind_t  *binds;
    const plc_sym_t   *syms;
    void              *block;
} plc_image_t;

/* Parse and verify. 0, or -1 with a message in err. Release with plc_image_free(). */
int  plc_image_load(const void *data, size_t len, plc_image_t *img, char *err, size_t en);
int  plc_image_load_file(const char *path, plc_image_t *img, char *err, size_t en);
void plc_image_free(plc_image_t *img);
/* Build the file from the parts (hdr: counts, cycle_us, safe_hold set by the
 * caller). Returns a malloc'ed buffer and its size, or NULL. */
void *plc_image_build(const plc_image_t *parts, size_t *len);
uint32_t plc_crc32(const void *data, size_t len);

#endif
