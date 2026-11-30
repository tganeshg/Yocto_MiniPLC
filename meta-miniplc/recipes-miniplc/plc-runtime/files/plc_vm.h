/*
 * PLC virtual machine: executes one scan of a compiled project (plc_image.h).
 *
 * Every value is an 8-byte cell: BOOL, integers and TIME as int64 (always within
 * the range of their type), REAL and LREAL as double. Instructions name cells by
 * number, so there is no stack and no allocation: the scan time is the sum of
 * the instructions executed. Loops are limited by an instruction budget.
 *
 * The same code runs in plc-runtime, in the simulator and in the tests.
 * Design: meta-miniplc/Docs/design/02-plc.md
 */
#ifndef PLC_VM_H
#define PLC_VM_H

#include <stdbool.h>
#include <stdint.h>

#define PLC_MAX_INSTR  10000U
#define PLC_MAX_CELLS  8192U
#define PLC_LOOP_BUDGET 20000      /* instructions re-run by loops, per scan */

typedef union {
    int64_t i;
    double  f;
} plc_cell_t;

typedef struct {
    uint8_t  op;
    uint8_t  _pad;
    uint16_t d, a, b;              /* cells; d is the target for jumps */
} plc_instr_t;

/* X(name, operands): operands is a string over d (writes cell), a, b (read cells),
 * j (jump target in d), x (array: base cell in a / d, EXT follows), f (function
 * block instance, first cell in a), n (cell count in d, only EXT). */
#define PLC_OPS(X) \
    X(END, "")   X(NOP, "")   X(MOV, "da") \
    X(AND, "dab") X(OR, "dab") X(XOR, "dab") X(ANDN, "dab") X(NOT, "da") \
    X(BAND, "dab") X(BOR, "dab") X(BXOR, "dab") X(BNOT, "da") X(SHL, "dab") X(SHR, "dab") \
    X(ADD, "dab") X(SUB, "dab") X(MUL, "dab") X(DIV, "dab") X(MOD, "dab") \
    X(NEG, "da") X(ABS, "da") X(MIN, "dab") X(MAX, "dab") \
    X(ADDF, "dab") X(SUBF, "dab") X(MULF, "dab") X(DIVF, "dab") \
    X(NEGF, "da") X(ABSF, "da") X(MINF, "dab") X(MAXF, "dab") X(SQRT, "da") \
    X(EQ, "dab") X(NE, "dab") X(LT, "dab") X(LE, "dab") \
    X(EQF, "dab") X(NEF, "dab") X(LTF, "dab") X(LEF, "dab") \
    X(I2F, "da") X(F2I, "da") X(TRUNC, "da") \
    X(W16, "da") X(WU16, "da") X(W32, "da") X(WU32, "da") X(WF32, "da") X(WF64, "da") \
    X(JMP, "j") X(JZ, "ja") X(JNZ, "ja") \
    X(LDX, "dxb") X(STX, "xab") X(EXT, "n") \
    X(TON, "f") X(TOF, "f") X(TP, "f") X(TONR, "f") \
    X(CTU, "f") X(CTD, "f") X(CTUD, "f") X(RTRIG, "f") X(FTRIG, "f") X(SR, "f") X(RS, "f")

typedef enum {
#define X(n, o) PLC_OP_##n,
    PLC_OPS(X)
#undef X
    PLC_OP_COUNT
} plc_op_t;

/* Cells of one function block instance, 0 if op is not one. */
unsigned plc_fb_cells(plc_op_t op);
/* Operand string from PLC_OPS. */
const char *plc_op_operands(plc_op_t op);

typedef enum {
    PLC_FAULT_NONE = 0,
    PLC_FAULT_INDEX,               /* array index out of range */
    PLC_FAULT_LOOP,                /* loop budget used up */
    PLC_FAULT_WATCHDOG,            /* scan took too long (plc-runtime) */
    PLC_FAULT_CRASH,               /* runtime crashed repeatedly (plc-runtime) */
    PLC_FAULT_IO                   /* GPIO failed (plc-runtime) */
} plc_fault_t;
const char *plc_fault_name(plc_fault_t f);

typedef struct {
    plc_cell_t *cell;
    int64_t     now_ms;            /* time at scan start */
    int32_t     budget;            /* set to PLC_LOOP_BUDGET before each scan */
    uint32_t    math_errors;       /* division by zero, not a number */
    uint32_t    fault_pc;
} plc_vm_t;

/* Run from start to END. The code must have passed plc_image_verify(). */
plc_fault_t plc_vm_run(plc_vm_t *vm, const plc_instr_t *code, uint32_t start);

#endif
