#include "plc_vm.h"

#include <math.h>
#include <stddef.h>

unsigned plc_fb_cells(plc_op_t op)
{
    switch (op) {
    case PLC_OP_TON: case PLC_OP_TOF: return 6;   /* IN PT Q ET | start running */
    case PLC_OP_TP:    return 7;                  /* IN PT Q ET | start running prev */
    case PLC_OP_TONR:  return 7;                  /* IN R PT Q ET | last prev */
    case PLC_OP_CTU: case PLC_OP_CTD: return 6;   /* CU R PV Q CV | prev */
    case PLC_OP_CTUD:  return 10;                 /* CU CD R LD PV QU QD CV | prevU prevD */
    case PLC_OP_RTRIG: case PLC_OP_FTRIG: return 3; /* CLK Q | prev */
    case PLC_OP_SR: case PLC_OP_RS: return 3;     /* S R Q1 */
    default: return 0;
    }
}

const char *plc_op_operands(plc_op_t op)
{
    static const char *const k[] = {
#define X(n, o) o,
        PLC_OPS(X)
#undef X
    };
    return (unsigned)op < PLC_OP_COUNT ? k[op] : NULL;
}

const char *plc_fault_name(plc_fault_t f)
{
    switch (f) {
    case PLC_FAULT_NONE:     return "";
    case PLC_FAULT_INDEX:    return "array index out of range";
    case PLC_FAULT_LOOP:     return "loop runs too long";
    case PLC_FAULT_WATCHDOG: return "scan took too long";
    case PLC_FAULT_CRASH:    return "runtime crashed";
    case PLC_FAULT_IO:       return "digital I/O failed";
    }
    return "unknown";
}

#define CV_MAX 2147483647LL

static void fb_timer(plc_op_t op, plc_cell_t *c, int64_t now)
{
    int64_t pt = c[1].i < 0 ? 0 : c[1].i;
    bool in = c[0].i != 0;
    switch (op) {
    case PLC_OP_TON:
        if (!in) { c[2].i = c[3].i = c[5].i = 0; break; }
        if (!c[5].i) { c[5].i = 1; c[4].i = now; }
        c[3].i = now - c[4].i < pt ? now - c[4].i : pt;
        c[2].i = c[3].i >= pt;
        break;
    case PLC_OP_TOF:
        if (in) { c[2].i = 1; c[3].i = c[5].i = 0; break; }
        if (c[2].i && !c[5].i) { c[5].i = 1; c[4].i = now; }
        if (c[5].i) {
            c[3].i = now - c[4].i < pt ? now - c[4].i : pt;
            if (c[3].i >= pt) { c[2].i = 0; c[5].i = 0; }
        }
        break;
    default: /* TP */
        if (in && !c[6].i && !c[5].i) { c[5].i = 1; c[4].i = now; }
        c[6].i = in;
        if (c[5].i) {
            c[3].i = now - c[4].i < pt ? now - c[4].i : pt;
            if (c[3].i >= pt) c[5].i = 0;
        }
        if (!c[5].i && !in) c[3].i = 0;
        c[2].i = c[5].i;
        break;
    }
}

static void fb_tonr(plc_cell_t *c, int64_t now)
{
    int64_t pt = c[2].i < 0 ? 0 : c[2].i;
    if (c[1].i) {
        c[4].i = 0;
    } else if (c[0].i && c[6].i) {
        int64_t add = now - c[5].i;
        c[4].i = c[4].i + add < pt ? c[4].i + add : pt;
    }
    c[6].i = c[0].i != 0;
    c[5].i = now;
    c[3].i = !c[1].i && c[4].i >= pt;
}

static void fb_counter(plc_op_t op, plc_cell_t *c)
{
    if (op == PLC_OP_CTUD) {
        bool u = c[0].i && !c[8].i, d = c[1].i && !c[9].i;
        c[8].i = c[0].i != 0;
        c[9].i = c[1].i != 0;
        if (c[2].i) c[7].i = 0;
        else if (c[3].i) c[7].i = c[4].i;
        else if (u != d) {
            if (u && c[7].i < CV_MAX) c[7].i++;
            if (d && c[7].i > -CV_MAX) c[7].i--;
        }
        c[5].i = c[7].i >= c[4].i;
        c[6].i = c[7].i <= 0;
        return;
    }
    bool edge = c[0].i && !c[5].i;
    c[5].i = c[0].i != 0;
    if (op == PLC_OP_CTU) {
        if (c[1].i) c[4].i = 0;
        else if (edge && c[4].i < CV_MAX) c[4].i++;
        c[3].i = c[4].i >= c[2].i;
    } else {
        if (c[1].i) c[4].i = c[2].i;
        else if (edge && c[4].i > -CV_MAX) c[4].i--;
        c[3].i = c[4].i <= 0;
    }
}

/* Double to integer, saturating; not a number gives 0. */
static int64_t to_int(plc_vm_t *vm, double x)
{
    if (isnan(x)) { vm->math_errors++; return 0; }
    if (x >= 9.2233720368547758e18) return INT64_MAX;
    if (x <= -9.2233720368547758e18) return INT64_MIN;
    return (int64_t)x;
}

/* Wrapping 64-bit arithmetic without undefined behaviour. */
#define WRAP(expr) ((int64_t)(expr))
#define U(x) ((uint64_t)(x))

plc_fault_t plc_vm_run(plc_vm_t *vm, const plc_instr_t *code, uint32_t start)
{
    static const void *const label[] = {
#define X(n, o) &&l_##n,
        PLC_OPS(X)
#undef X
    };
    plc_cell_t *const c = vm->cell;
    const plc_instr_t *p = code + start;

#define NEXT   do { p++; goto *label[p->op]; } while (0)
#define D      c[p->d]
#define A      c[p->a]
#define B      c[p->b]
#define FAULT(f) do { vm->fault_pc = (uint32_t)(p - code); return f; } while (0)

    goto *label[p->op];

l_END:  return PLC_FAULT_NONE;
l_NOP:  NEXT;
l_MOV:  D = A; NEXT;
l_AND:  D.i = A.i & B.i; NEXT;                  /* BOOL is always 0 or 1 */
l_OR:   D.i = A.i | B.i; NEXT;
l_XOR:  D.i = A.i ^ B.i; NEXT;
l_ANDN: D.i = A.i & (B.i ^ 1); NEXT;
l_NOT:  D.i = A.i ^ 1; NEXT;
l_BAND: D.i = A.i & B.i; NEXT;
l_BOR:  D.i = A.i | B.i; NEXT;
l_BXOR: D.i = A.i ^ B.i; NEXT;
l_BNOT: D.i = ~A.i; NEXT;
l_SHL:  D.i = B.i < 0 || B.i > 63 ? 0 : WRAP(U(A.i) << B.i); NEXT;
l_SHR:  D.i = B.i < 0 || B.i > 63 ? 0 : WRAP(U(A.i) >> B.i); NEXT;
l_ADD:  D.i = WRAP(U(A.i) + U(B.i)); NEXT;
l_SUB:  D.i = WRAP(U(A.i) - U(B.i)); NEXT;
l_MUL:  D.i = WRAP(U(A.i) * U(B.i)); NEXT;
l_DIV:
    if (B.i == 0) { vm->math_errors++; D.i = 0; }
    else if (B.i == -1) D.i = WRAP(0 - U(A.i));
    else D.i = A.i / B.i;
    NEXT;
l_MOD:
    if (B.i == 0) { vm->math_errors++; D.i = 0; }
    else if (B.i == -1) D.i = 0;
    else D.i = A.i % B.i;
    NEXT;
l_NEG:  D.i = WRAP(0 - U(A.i)); NEXT;
l_ABS:  D.i = A.i < 0 ? WRAP(0 - U(A.i)) : A.i; NEXT;
l_MIN:  D.i = A.i < B.i ? A.i : B.i; NEXT;
l_MAX:  D.i = A.i > B.i ? A.i : B.i; NEXT;
l_ADDF: D.f = A.f + B.f; NEXT;
l_SUBF: D.f = A.f - B.f; NEXT;
l_MULF: D.f = A.f * B.f; NEXT;
l_DIVF:
    if (B.f == 0.0) { vm->math_errors++; D.f = 0.0; }
    else D.f = A.f / B.f;
    NEXT;
l_NEGF: D.f = -A.f; NEXT;
l_ABSF: D.f = fabs(A.f); NEXT;
l_MINF: D.f = A.f < B.f ? A.f : B.f; NEXT;
l_MAXF: D.f = A.f > B.f ? A.f : B.f; NEXT;
l_SQRT:
    if (A.f < 0.0) { vm->math_errors++; D.f = 0.0; }
    else D.f = sqrt(A.f);
    NEXT;
l_EQ:   D.i = A.i == B.i; NEXT;
l_NE:   D.i = A.i != B.i; NEXT;
l_LT:   D.i = A.i < B.i; NEXT;
l_LE:   D.i = A.i <= B.i; NEXT;
l_EQF:  D.i = A.f == B.f; NEXT;
l_NEF:  D.i = A.f != B.f; NEXT;
l_LTF:  D.i = A.f < B.f; NEXT;
l_LEF:  D.i = A.f <= B.f; NEXT;
l_I2F:  D.f = (double)A.i; NEXT;
l_F2I:  D.i = to_int(vm, rint(A.f)); NEXT;
l_TRUNC: D.i = to_int(vm, trunc(A.f)); NEXT;
l_W16:  D.i = (int16_t)(uint16_t)U(A.i); NEXT;
l_WU16: D.i = (uint16_t)U(A.i); NEXT;
l_W32:  D.i = (int32_t)(uint32_t)U(A.i); NEXT;
l_WU32: D.i = (uint32_t)U(A.i); NEXT;
l_WF32: {
    double x = (double)(float)A.f;
    if (!isfinite(x)) { vm->math_errors++; x = 0.0; }
    D.f = x;
    NEXT;
}
l_WF64: {
    double x = A.f;
    if (!isfinite(x)) { vm->math_errors++; x = 0.0; }
    D.f = x;
    NEXT;
}
l_JZ:   if (A.i) NEXT; goto l_JMP;
l_JNZ:  if (!A.i) NEXT;
l_JMP: {
    const plc_instr_t *t = code + p->d;
    if (t <= p) {
        vm->budget -= (int32_t)(p - t) + 1;
        if (vm->budget < 0) FAULT(PLC_FAULT_LOOP);
    }
    p = t;
    goto *label[p->op];
}
l_LDX:
    if (U(B.i) >= p[1].d) FAULT(PLC_FAULT_INDEX);
    D = c[p->a + (uint32_t)B.i];
    p++;
    NEXT;
l_STX:
    if (U(B.i) >= p[1].d) FAULT(PLC_FAULT_INDEX);
    c[p->d + (uint32_t)B.i] = A;
    p++;
    NEXT;
l_EXT:  NEXT;
l_TON: l_TOF: l_TP:
    fb_timer((plc_op_t)p->op, &A, vm->now_ms); NEXT;
l_TONR: fb_tonr(&A, vm->now_ms); NEXT;
l_CTU: l_CTD: l_CTUD:
    fb_counter((plc_op_t)p->op, &A); NEXT;
l_RTRIG: (&A)[1].i = A.i && !(&A)[2].i; (&A)[2].i = A.i; NEXT;
l_FTRIG: (&A)[1].i = !A.i && (&A)[2].i; (&A)[2].i = A.i; NEXT;
l_SR:   (&A)[2].i = A.i || ((&A)[2].i && !(&A)[1].i); NEXT;
l_RS:   (&A)[2].i = !(&A)[1].i && (A.i || (&A)[2].i); NEXT;
}
