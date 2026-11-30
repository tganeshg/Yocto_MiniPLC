/*
 * One pass, no syntax tree: expressions emit code as they are parsed. Ladder
 * rungs are walked the same way, and their operands go through the same
 * expression code, so LD and ST cannot behave differently.
 *
 * Cells get a provisional number: variables from 0, constants from C_BASE,
 * temporaries from T_BASE. They are put one after the other at the end.
 */
#define _GNU_SOURCE
#include "plc_compile.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define C_BASE 0x4000U
#define T_BASE 0x8000U
#define MAX_CONST 4096U
#define MAX_TEMP  2048U
#define MAX_VARS  4096U
#define MAX_SCOPES 512U
#define MAX_DIAGS 100
#define MAX_DEPTH 40               /* nesting of expressions, statements, rungs */
#define MAX_BLOCKS 64
#define MAX_FB_DEPTH 8
#define VNAME 32

/* Value types beyond plc_type_t. */
enum { VT_INT_LIT = PLC_T_COUNT, VT_REAL_LIT, VT_VOID, VT_ERR };

typedef struct {
    int      type;                 /* plc_type_t or VT_ */
    uint16_t cell;
    bool     computed;             /* result of arithmetic, not yet range-checked */
    int64_t  i;                    /* literals */
    double   f;
} val_t;

typedef enum { VK_LOCAL, VK_CONST, VK_INPUT, VK_OUTPUT, VK_INOUT, VK_GLOBAL } vkind_t;

typedef struct {
    char     name[VNAME];
    int      type;                 /* plc_type_t, or -1 if fb / block */
    int      fb;                   /* plc_op_t of a standard block, or 0 */
    int      block;                /* user block index, or -1 */
    int      scope;                /* scope the variable is in */
    int      inner;                /* scope of a user block instance */
    uint16_t cell;
    uint16_t count;                /* 0 = not an array */
    int32_t  lo;                   /* lowest array index */
    uint8_t  kind, retain;
    bool     read, written, coil;
    int      writer_prog;
} var_t;

typedef struct { char name[PLC_ID_LEN]; int first_var, n_vars; int parent_block; } scope_t;

typedef struct {
    char     id[PLC_ID_LEN];
    int      type;                 /* plc_type_t or -1 (text) */
    uint32_t address, words;
    bool     plc_or_sys;
} tag_t;

/* ===== lexer =========================================================== */

typedef enum {
    T_EOF, T_IDENT, T_INT, T_REAL, T_TIME, T_REG, T_ASSIGN, T_ARROW, T_NE, T_LE, T_GE, T_POW, T_RANGE, T_BAD,
    T_CHAR = 128                   /* T_CHAR + character */
} tok_t;

typedef struct {
    const char *src, *p;
    int   line, col;               /* of the current token */
    const char *line_start;
    int   cur_line;
    tok_t t;
    char  text[128];
    int64_t i;
    double  f;
    int   reg_type;
} lex_t;

typedef struct {
    struct json_object *diags, *probes, *probe_prog, *project;
    int  errors, n_diags;
    lex_t lx;
    int  depth;

    plc_instr_t code[PLC_MAX_INSTR + 8];
    plc_line_t  lines[PLC_MAX_INSTR + 8];
    uint32_t    n_code;
    bool        code_full;

    plc_cell_t  init[C_BASE];      /* start values of variables */
    uint32_t    n_cells;
    plc_cell_t  konst[MAX_CONST];
    uint32_t    n_konst;
    uint32_t    n_temp, max_temp;
    bool        full;              /* out of cells, reported once */

    var_t    var[MAX_VARS];
    uint32_t n_vars;
    scope_t  scope[MAX_SCOPES];
    int      n_scopes, scope_cur;
    tag_t   *tag;
    uint32_t n_tags;

    plc_bind_t bind[PLC_MAX_BINDS];
    bool       bind_ok_used[PLC_MAX_BINDS];
    uint32_t   n_binds;
    plc_prog_t prog[PLC_MAX_PROGS];
    uint32_t   n_progs;
    int        cur_prog;           /* index, -1 outside */
    const char *where;             /* program or block name for messages */
    int        cur_line;
    bool       st;                 /* compiling text: lx.line is the line */
    const char *cur_elem;
    int        loop_exit[MAX_DEPTH], n_loop;   /* chains of EXIT jumps */
    int        ret_chain;
    bool       in_block;
    double     cost, mult;
    bool       open_loop;
    bool       writes_do;
    struct json_object *blocks[MAX_BLOCKS];
    int        n_blocks, fb_depth;
    uint32_t   plc_addr;
} cc_t;

static void diag(cc_t *cc, const char *sev, int line, int col, const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));
static void diag(cc_t *cc, const char *sev, int line, int col, const char *fmt, ...)
{
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    bool err = !strcmp(sev, "error");

    /* A block is compiled once per instance: report its messages once. */
    for (size_t i = 0; i < json_object_array_length(cc->diags); i++) {
        struct json_object *d = json_object_array_get_idx(cc->diags, i), *j;
        bool same = json_object_object_get_ex(d, "msg", &j) && !strcmp(json_object_get_string(j), msg);
        same = same && json_object_object_get_ex(d, "line", &j) && json_object_get_int(j) == line;
        same = same && json_object_object_get_ex(d, "prog", &j) &&
               !strcmp(json_object_get_string(j), cc->where ? cc->where : "");
        same = same && json_object_object_get_ex(d, "col", &j) && json_object_get_int(j) == col;
        if (json_object_object_get_ex(d, "elem", &j))
            same = same && cc->cur_elem && !strcmp(json_object_get_string(j), cc->cur_elem);
        if (same) return;
    }
    if (err) cc->errors++;
    if (cc->n_diags >= MAX_DIAGS) return;
    cc->n_diags++;
    struct json_object *d = json_object_new_object();
    json_object_object_add(d, "sev", json_object_new_string(sev));
    json_object_object_add(d, "prog", json_object_new_string(cc->where ? cc->where : ""));
    json_object_object_add(d, "line", json_object_new_int(line));
    json_object_object_add(d, "col", json_object_new_int(col));
    if (cc->cur_elem) json_object_object_add(d, "elem", json_object_new_string(cc->cur_elem));
    json_object_object_add(d, "msg", json_object_new_string(msg));
    json_object_array_add(cc->diags, d);
}
#define HERE          (cc->st ? cc->lx.line : cc->cur_line)
#define ERR(...)      diag(cc, "error", HERE, cc->lx.col, __VA_ARGS__)
#define ERR_AT(l, c, ...) diag(cc, "error", l, c, __VA_ARGS__)
#define WARN(...)     diag(cc, "warning", HERE, cc->lx.col, __VA_ARGS__)

static void lex_init(lex_t *lx, const char *src)
{
    memset(lx, 0, sizeof(*lx));
    lx->src = lx->p = lx->line_start = src;
    lx->cur_line = 1;
}

static int type_by_name(const char *s)
{
    for (int t = 0; t < PLC_T_COUNT; t++)
        if (!strcasecmp(s, plc_type_name((plc_type_t)t))) return t;
    return -1;
}

/* "1h2m3s4ms" after T#. Milliseconds, or -1. */
static int64_t time_text(const char *s)
{
    bool neg = *s == '-';
    if (neg) s++;
    double total = 0;
    bool any = false;
    while (*s) {
        char *e;
        if (!isdigit((unsigned char)*s)) return INT64_MIN;
        double v = strtod(s, &e);
        double k;
        if (!strncasecmp(e, "ms", 2)) { k = 1; e += 2; }
        else if (tolower((unsigned char)*e) == 'd') { k = 86400000; e++; }
        else if (tolower((unsigned char)*e) == 'h') { k = 3600000; e++; }
        else if (tolower((unsigned char)*e) == 'm') { k = 60000; e++; }
        else if (tolower((unsigned char)*e) == 's') { k = 1000; e++; }
        else return INT64_MIN;
        total += v * k;
        any = true;
        s = e;
        if (*s == '_') s++;
    }
    if (!any || total > 1e13) return INT64_MIN;
    return (int64_t)(neg ? -total : total);
}

static void lex_next(cc_t *cc)
{
    lex_t *lx = &cc->lx;
    for (;;) {                                   /* spaces and comments */
        char c = *lx->p;
        if (c == '\n') { lx->p++; lx->cur_line++; lx->line_start = lx->p; continue; }
        if (c == ' ' || c == '\t' || c == '\r') { lx->p++; continue; }
        if (c == '/' && lx->p[1] == '/') { while (*lx->p && *lx->p != '\n') lx->p++; continue; }
        if ((c == '(' && lx->p[1] == '*') || (c == '/' && lx->p[1] == '*')) {
            const char *end = c == '(' ? "*)" : "*/";
            int l0 = lx->cur_line, c0 = (int)(lx->p - lx->line_start) + 1;
            lx->p += 2;
            while (*lx->p && !(lx->p[0] == end[0] && lx->p[1] == end[1])) {
                if (*lx->p == '\n') { lx->cur_line++; lx->line_start = lx->p + 1; }
                lx->p++;
            }
            if (!*lx->p) { diag(cc, "error", l0, c0, "comment is not closed"); continue; }
            lx->p += 2;
            continue;
        }
        break;
    }
    lx->line = lx->cur_line;
    lx->col = (int)(lx->p - lx->line_start) + 1;
    const char *s = lx->p;
    size_t n = 0;
    lx->text[0] = '\0';

    if (!*s) { lx->t = T_EOF; return; }
    if (isalpha((unsigned char)*s) || *s == '_') {
        while (isalnum((unsigned char)s[n]) || s[n] == '_') n++;
        if (s[n] == '#') {                       /* T#5s, INT#5, TIME#1m */
            size_t k = n + 1;
            while (isalnum((unsigned char)s[k]) || s[k] == '_' || s[k] == '.' || (s[k] == '-' && k == n + 1)) k++;
            char pre[16], body[64];
            snprintf(pre, sizeof(pre), "%.*s", (int)(n < 15 ? n : 15), s);
            snprintf(body, sizeof(body), "%.*s", (int)(k - n - 1 < 63 ? k - n - 1 : 63), s + n + 1);
            lx->p = s + k;
            snprintf(lx->text, sizeof(lx->text), "%.*s", (int)(k < 127 ? k : 127), s);
            if (!strcasecmp(pre, "T") || !strcasecmp(pre, "TIME")) {
                lx->i = time_text(body);
                if (lx->i == INT64_MIN) {
                    diag(cc, "error", lx->line, lx->col, "\"%s\" is not a time, write for example T#5s or T#1m30s", lx->text);
                    lx->i = 0;
                }
                lx->t = T_TIME;
                return;
            }
            char *e;
            int ty = type_by_name(pre);
            if (ty >= 0 && plc_type_is_float((plc_type_t)ty)) { lx->f = strtod(body, &e); lx->t = T_REAL; }
            else if (ty >= 0) { lx->i = strtoll(body, &e, 10); lx->t = T_INT; }
            else { lx->t = T_BAD; return; }
            if (*e) lx->t = T_BAD;
            return;
        }
        snprintf(lx->text, sizeof(lx->text), "%.*s", (int)(n < 127 ? n : 127), s);
        lx->p = s + n;
        lx->t = T_IDENT;
        return;
    }
    if (isdigit((unsigned char)*s)) {
        char num[64];
        size_t k = 0;
        bool real = false;
        if ((!strncmp(s, "16#", 3) || !strncmp(s, "2#", 2) || !strncmp(s, "8#", 2))) {
            int base = s[0] == '1' ? 16 : s[0] - '0';
            n = base == 16 ? 3 : 2;
            while ((isalnum((unsigned char)s[n]) || s[n] == '_') && k < 62) { if (s[n] != '_') num[k++] = s[n]; n++; }
            num[k] = '\0';
            char *e;
            errno = 0;
            lx->i = (int64_t)strtoull(num, &e, base);
            lx->t = *e || k == 0 || errno ? T_BAD : T_INT;
            snprintf(lx->text, sizeof(lx->text), "%.*s", (int)n, s);
            lx->p = s + n;
            return;
        }
        while (k < 60) {
            char c = s[n];
            if (c == '_') { n++; continue; }
            if (isdigit((unsigned char)c)) { num[k++] = c; n++; continue; }
            if (c == '.' && !real && isdigit((unsigned char)s[n + 1])) { real = true; num[k++] = c; n++; continue; }
            if ((c == 'e' || c == 'E') && (isdigit((unsigned char)s[n + 1]) ||
                ((s[n + 1] == '-' || s[n + 1] == '+') && isdigit((unsigned char)s[n + 2])))) {
                real = true; num[k++] = 'e'; n++;
                if (s[n] == '-' || s[n] == '+') num[k++] = s[n++];
                while (isdigit((unsigned char)s[n]) && k < 60) num[k++] = s[n++];
                break;
            }
            break;
        }
        num[k] = '\0';
        lx->p = s + n;
        snprintf(lx->text, sizeof(lx->text), "%s", num);
        errno = 0;
        if (real) { lx->f = strtod(num, NULL); lx->t = isfinite(lx->f) ? T_REAL : T_BAD; }
        else { lx->i = strtoll(num, NULL, 10); lx->t = errno ? T_BAD : T_INT; }
        if (isalpha((unsigned char)*lx->p)) { lx->p++; lx->t = T_BAD; }
        return;
    }
    if (*s == '%' && (s[1] == 'R' || s[1] == 'r')) {
        char *e;
        long a = strtol(s + 2, &e, 10);
        lx->reg_type = PLC_T_UINT;
        lx->i = a;
        lx->t = e == s + 2 || a < 0 || a > 49999 ? T_BAD : T_REG;
        if (*e == ':' && isalpha((unsigned char)e[1])) {
            size_t k = 1;
            while (isalnum((unsigned char)e[k])) k++;
            char ty[16];
            snprintf(ty, sizeof(ty), "%.*s", (int)(k - 1 < 15 ? k - 1 : 15), e + 1);
            lx->reg_type = type_by_name(ty);
            if (lx->reg_type < 0 || lx->reg_type == PLC_T_TIME) lx->t = T_BAD;
            e += k;
        }
        snprintf(lx->text, sizeof(lx->text), "%.*s", (int)(e - s < 40 ? e - s : 40), s);
        lx->p = e;
        return;
    }
    static const struct { const char *s; tok_t t; } k2[] = {
        { ":=", T_ASSIGN }, { "=>", T_ARROW }, { "<>", T_NE }, { "<=", T_LE }, { ">=", T_GE },
        { "**", T_POW }, { "..", T_RANGE },
    };
    for (size_t i = 0; i < sizeof(k2) / sizeof(k2[0]); i++)
        if (s[0] == k2[i].s[0] && s[1] == k2[i].s[1]) {
            lx->t = k2[i].t;
            lx->p = s + 2;
            snprintf(lx->text, sizeof(lx->text), "%s", k2[i].s);
            return;
        }
    lx->t = (tok_t)(T_CHAR + (unsigned char)*s);
    snprintf(lx->text, sizeof(lx->text), "%c", isprint((unsigned char)*s) ? *s : '?');
    lx->p = s + 1;
    if (!strchr("+-*/=<>()[],;:.&", *s)) lx->t = T_BAD;
}

#define CH(c) ((tok_t)(T_CHAR + (c)))
static bool is_ch(cc_t *cc, char c) { return cc->lx.t == CH((unsigned char)c); }
static bool is_kw(cc_t *cc, const char *kw) { return cc->lx.t == T_IDENT && !strcasecmp(cc->lx.text, kw); }
static const char *tok_text(cc_t *cc) { return cc->lx.t == T_EOF ? "the end" : cc->lx.text; }

/* ===== code and cells ================================================== */

static uint32_t emit(cc_t *cc, plc_op_t op, uint32_t d, uint32_t a, uint32_t b)
{
    if (cc->n_code >= PLC_MAX_INSTR) {
        if (!cc->code_full) ERR("the project is too big (more than %u instructions)", PLC_MAX_INSTR);
        cc->code_full = true;
        return PLC_MAX_INSTR - 1;
    }
    cc->code[cc->n_code] = (plc_instr_t){ .op = (uint8_t)op, .d = (uint16_t)d, .a = (uint16_t)a, .b = (uint16_t)b };
    cc->lines[cc->n_code] = (plc_line_t){ .prog = (uint16_t)(cc->cur_prog < 0 ? 0 : cc->cur_prog),
                                         .line = (uint16_t)cc->cur_line };
    if (op != PLC_OP_EXT) cc->cost += cc->mult;
    return cc->n_code++;
}

static uint16_t cells_new(cc_t *cc, unsigned n)
{
    if (cc->n_cells + n + cc->n_konst + cc->max_temp >= PLC_MAX_CELLS - 16) {
        if (!cc->full) ERR("the project uses too much memory (more than %u values)", PLC_MAX_CELLS);
        cc->full = true;
        return 0;
    }
    uint16_t c = (uint16_t)cc->n_cells;
    cc->n_cells += n;
    return c;
}

static uint16_t temp_new(cc_t *cc)
{
    if (cc->n_temp >= MAX_TEMP || cc->n_cells + cc->n_konst + cc->n_temp >= PLC_MAX_CELLS - 16) {
        if (!cc->full) ERR("expression is too complicated");
        cc->full = true;
        return T_BASE;
    }
    uint16_t t = (uint16_t)(T_BASE + cc->n_temp++);
    if (cc->n_temp > cc->max_temp) cc->max_temp = cc->n_temp;
    return t;
}

static uint16_t konst_bits(cc_t *cc, plc_cell_t v)
{
    for (uint32_t i = 0; i < cc->n_konst; i++)
        if (cc->konst[i].i == v.i) return (uint16_t)(C_BASE + i);
    if (cc->n_konst >= MAX_CONST) {
        if (!cc->full) ERR("too many different constants");
        cc->full = true;
        return C_BASE;
    }
    cc->konst[cc->n_konst] = v;
    return (uint16_t)(C_BASE + cc->n_konst++);
}
static uint16_t konst_i(cc_t *cc, int64_t i) { return konst_bits(cc, (plc_cell_t){ .i = i }); }
static uint16_t konst_f(cc_t *cc, double f)  { return konst_bits(cc, (plc_cell_t){ .f = f == 0.0 ? 0.0 : f }); }

static val_t v_err(void)  { return (val_t){ .type = VT_ERR, .cell = T_BASE }; }
static val_t v_of(int type, uint16_t cell) { return (val_t){ .type = type, .cell = cell }; }
static val_t v_int(int64_t i) { return (val_t){ .type = VT_INT_LIT, .i = i }; }

static const char *vt_name(int t)
{
    return t < PLC_T_COUNT ? plc_type_name((plc_type_t)t) : t == VT_INT_LIT ? "a whole number"
         : t == VT_REAL_LIT ? "a number with decimals" : t == VT_VOID ? "nothing" : "an error";
}
static bool is_int(int t)  { return (t >= PLC_T_INT && t <= PLC_T_LINT) || t == VT_INT_LIT; }
static bool is_flt(int t)  { return t == PLC_T_REAL || t == PLC_T_LREAL || t == VT_REAL_LIT; }
static bool is_lit(int t)  { return t == VT_INT_LIT || t == VT_REAL_LIT; }

static const int64_t k_min[] = { 0, -32768, 0, INT32_MIN, 0, INT64_MIN };
static const int64_t k_max[] = { 1, 32767, 65535, INT32_MAX, UINT32_MAX, INT64_MAX };
static bool fits(int64_t v, int t) { return v >= k_min[t] && v <= k_max[t]; }
/* every value of int type a can be held by int type b */
static bool widens(int a, int b) { return k_min[a] >= k_min[b] && k_max[a] <= k_max[b]; }

static void emit_wrap(cc_t *cc, int type, uint16_t cell)
{
    switch (type) {
    case PLC_T_INT:   emit(cc, PLC_OP_W16, cell, cell, 0); break;
    case PLC_T_UINT:  emit(cc, PLC_OP_WU16, cell, cell, 0); break;
    case PLC_T_DINT:  emit(cc, PLC_OP_W32, cell, cell, 0); break;
    case PLC_T_UDINT: emit(cc, PLC_OP_WU32, cell, cell, 0); break;
    case PLC_T_REAL:  emit(cc, PLC_OP_WF32, cell, cell, 0); break;
    default: break;
    }
}

/* Cell holding v as `type`, or an error. */
static uint16_t convert(cc_t *cc, val_t v, int type, int line, int col)
{
    if (v.type == VT_ERR || type == VT_ERR) return T_BASE;
    if (v.type == type) return v.cell;
    if (v.type == VT_INT_LIT) {
        if (type == PLC_T_BOOL && (v.i == 0 || v.i == 1)) return konst_i(cc, v.i);
        if (is_int(type)) {
            if (fits(v.i, type)) return konst_i(cc, v.i);
            ERR_AT(line, col, "%lld does not fit %s", (long long)v.i, plc_type_name((plc_type_t)type));
            return T_BASE;
        }
        if (is_flt(type)) return konst_f(cc, type == PLC_T_REAL ? (double)(float)v.i : (double)v.i);
        if (type == PLC_T_TIME) {
            if (v.i == 0) return konst_i(cc, 0);
            ERR_AT(line, col, "a TIME is needed, write for example T#%llds", (long long)v.i);
            return T_BASE;
        }
    }
    if (v.type == VT_REAL_LIT && is_flt(type)) {
        double f = type == PLC_T_REAL ? (double)(float)v.f : v.f;
        if (isfinite(f)) return konst_f(cc, f);
        ERR_AT(line, col, "number does not fit REAL");
        return T_BASE;
    }
    if (v.type < PLC_T_COUNT) {
        if (is_int(v.type) && is_int(type) && widens(v.type, type)) return v.cell;
        if (is_int(v.type) && is_flt(type)) {
            uint16_t t = temp_new(cc);
            emit(cc, PLC_OP_I2F, t, v.cell, 0);
            if (type == PLC_T_REAL) emit(cc, PLC_OP_WF32, t, t, 0);
            return t;
        }
        if (v.type == PLC_T_REAL && type == PLC_T_LREAL) return v.cell;
        if (v.type == PLC_T_LREAL && type == PLC_T_REAL) {
            uint16_t t = temp_new(cc);
            emit(cc, PLC_OP_WF32, t, v.cell, 0);
            return t;
        }
        if (type < PLC_T_COUNT && type != PLC_T_BOOL && v.type != PLC_T_BOOL) {
            ERR_AT(line, col, "%s is needed but this is %s, use %s_TO_%s( )", plc_type_name((plc_type_t)type),
                   vt_name(v.type), plc_type_name((plc_type_t)v.type), plc_type_name((plc_type_t)type));
            return T_BASE;
        }
    }
    ERR_AT(line, col, "%s is needed but this is %s", vt_name(type), vt_name(v.type));
    return T_BASE;
}

/* Give a literal a type of its own. */
static val_t settle(cc_t *cc, val_t v)
{
    if (v.type == VT_INT_LIT) {
        int t = fits(v.i, PLC_T_INT) ? PLC_T_INT : fits(v.i, PLC_T_DINT) ? PLC_T_DINT
              : fits(v.i, PLC_T_UDINT) ? PLC_T_UDINT : PLC_T_LINT;
        return v_of(t, konst_i(cc, v.i));
    }
    if (v.type == VT_REAL_LIT) return v_of(PLC_T_LREAL, konst_f(cc, v.f));
    return v;
}

/* Common type of two operands for arithmetic and comparison, or VT_ERR. */
static int common(val_t a, val_t b)
{
    if (a.type == VT_ERR || b.type == VT_ERR) return VT_ERR;
    if (a.type == b.type) return a.type;
    if (is_int(a.type) && is_int(b.type)) {
        if (a.type == VT_INT_LIT && fits(a.i, b.type)) return b.type;
        if (b.type == VT_INT_LIT && fits(b.i, a.type)) return a.type;
        for (int t = PLC_T_INT; t <= PLC_T_LINT; t++) {
            bool oa = a.type == VT_INT_LIT ? fits(a.i, t) : widens(a.type, t);
            bool ob = b.type == VT_INT_LIT ? fits(b.i, t) : widens(b.type, t);
            if (oa && ob) return t;
        }
        return PLC_T_LINT;
    }
    if ((is_int(a.type) || is_flt(a.type)) && (is_int(b.type) || is_flt(b.type))) {
        int fa = is_flt(a.type) ? a.type : -1, fb = is_flt(b.type) ? b.type : -1;
        if (fa == PLC_T_LREAL || fb == PLC_T_LREAL) return PLC_T_LREAL;
        if (fa == PLC_T_REAL || fb == PLC_T_REAL) {
            int other = fa == PLC_T_REAL ? b.type : a.type;     /* a REAL cannot hold every DINT */
            return other == PLC_T_REAL || is_lit(other) || other == PLC_T_INT || other == PLC_T_UINT
                 ? PLC_T_REAL : PLC_T_LREAL;
        }
        return PLC_T_LREAL;
    }
    return VT_ERR;
}

/* ===== variables, tags, registers ====================================== */

static var_t *find_in(cc_t *cc, int scope, const char *name)
{
    const scope_t *s = &cc->scope[scope];
    for (int i = 0; i < s->n_vars; i++)
        if (!strcasecmp(cc->var[s->first_var + i].name, name)) return &cc->var[s->first_var + i];
    return NULL;
}

static const tag_t *find_tag(cc_t *cc, const char *id)
{
    for (uint32_t i = 0; i < cc->n_tags; i++)
        if (!strcasecmp(cc->tag[i].id, id)) return &cc->tag[i];
    return NULL;
}

static int type_words(int t)
{
    return t <= PLC_T_UINT ? 1 : t == PLC_T_DINT || t == PLC_T_UDINT || t == PLC_T_REAL || t == PLC_T_TIME ? 2 : 4;
}

static plc_bind_t *bind_get(cc_t *cc, int kind, int type, uint32_t addr, const char *id)
{
    for (uint32_t i = 0; i < cc->n_binds; i++) {
        plc_bind_t *b = &cc->bind[i];
        if (b->kind == kind && b->addr == addr && !strcmp(b->id, id ? id : "") &&
            (kind == PLC_B_TAG_IN || kind == PLC_B_TAG_OUT || b->type == type))
            return b;
    }
    if (cc->n_binds >= PLC_MAX_BINDS) {
        ERR("too many tags and registers used (max %u)", PLC_MAX_BINDS);
        return NULL;
    }
    plc_bind_t *b = &cc->bind[cc->n_binds++];
    memset(b, 0, sizeof(*b));
    b->kind = (uint8_t)kind;
    b->type = (uint8_t)type;
    b->addr = addr;
    b->ok_cell = PLC_NO_CELL;
    b->cell = cells_new(cc, 1);
    if (id) snprintf(b->id, sizeof(b->id), "%s", id);
    if (plc_type_is_float((plc_type_t)type)) cc->init[b->cell].f = 0.0;
    return b;
}

static struct json_object *jget(struct json_object *o, const char *k, enum json_type t)
{
    struct json_object *j = NULL;
    return o && json_object_is_type(o, json_type_object) && json_object_object_get_ex(o, k, &j) &&
           json_object_is_type(j, t) ? j : NULL;
}
static const char *jstr(struct json_object *o, const char *k, const char *d)
{
    struct json_object *j = jget(o, k, json_type_string);
    return j ? json_object_get_string(j) : d;
}
static int jint(struct json_object *o, const char *k, int d)
{
    struct json_object *j = jget(o, k, json_type_int);
    return j ? json_object_get_int(j) : d;
}
static bool jbool(struct json_object *o, const char *k, bool d)
{
    struct json_object *j = jget(o, k, json_type_boolean);
    return j ? json_object_get_boolean(j) : d;
}
static double jnum(struct json_object *o, const char *k, double d)
{
    struct json_object *j = NULL;
    if (!o || !json_object_is_type(o, json_type_object) || !json_object_object_get_ex(o, k, &j)) return d;
    return json_object_is_type(j, json_type_double) || json_object_is_type(j, json_type_int)
         ? json_object_get_double(j) : d;
}

/* What an operand names: where to read and write it. */
typedef struct {
    int      type;                 /* plc_type_t, VT_ERR */
    uint16_t cell;
    bool     indexed;              /* array element: base cell, index, count */
    uint16_t idx;
    uint16_t count;
    bool     writable, is_do;
    var_t   *var;                  /* also set for a block instance: type VT_VOID */
    plc_bind_t *reg;               /* register, becomes REG_OUT when written */
    char     name[PLC_ID_LEN];
} ref_t;

static val_t expr(cc_t *cc);

static bool dio_ref(cc_t *cc, const char *id, ref_t *r)
{
    int n;
    char k;
    if (sscanf(id, "io.d%c%d%n", &k, &n, (int[]){0}) != 2 || n < 1 || n > (int)PLC_DO_COUNT) return false;
    char chk[16];
    snprintf(chk, sizeof(chk), "io.d%c%d", k, n);
    if (strcasecmp(chk, id) || (k != 'i' && k != 'o')) return false;
    plc_bind_t *b = bind_get(cc, k == 'i' ? PLC_B_DI : PLC_B_DO, PLC_T_BOOL, (uint32_t)n - 1, NULL);
    r->type = PLC_T_BOOL;
    r->cell = b ? b->cell : T_BASE;
    r->writable = k == 'o';
    r->is_do = k == 'o';
    return true;
}

/* Parse an operand starting at the current identifier or register. */
static ref_t reference(cc_t *cc)
{
    ref_t r = { .type = VT_ERR, .cell = T_BASE };
    int line = cc->lx.line, col = cc->lx.col;

    char path[4][VNAME + 8];
    int n = 0;
    char full[PLC_ID_LEN] = "";
    for (;;) {
        if (cc->lx.t != T_IDENT && !(n > 0 && cc->lx.t == T_INT)) {
            ERR_AT(line, col, "a name is needed, not \"%s\"", tok_text(cc));
            return r;
        }
        if (n < 4) snprintf(path[n], sizeof(path[n]), "%.*s", VNAME + 7, cc->lx.text);
        size_t fl = strlen(full);
        snprintf(full + fl, sizeof(full) - fl, "%s%s", n ? "." : "", cc->lx.text);
        n++;
        lex_next(cc);
        if (!is_ch(cc, '.') || n >= 4) break;
        lex_next(cc);
    }
    snprintf(r.name, sizeof(r.name), "%s", full);

    /* Local variable, then project variable, then "plc.x", then a tag. */
    int at = 0;
    var_t *v = find_in(cc, cc->scope_cur, path[0]);
    if (!v && !cc->in_block) v = find_in(cc, 0, path[0]);
    if (!v && n > 1 && !strcasecmp(path[0], "plc")) { v = find_in(cc, 0, path[1]); at = 1; }
    if (v) {
        v->read = true;                           /* corrected by the caller for writes */
        r.var = v;
        while (v->inner >= 0 || v->fb) {          /* block instance */
            if (++at >= n) { r.type = VT_VOID; return r; }
            if (v->inner >= 0) {
                var_t *m = find_in(cc, v->inner, path[at]);
                if (!m || m->kind == VK_LOCAL || m->kind == VK_CONST) {
                    ERR_AT(line, col, "%s has no input or output \"%s\"", v->name, path[at]);
                    return r;
                }
                m->read = true;
                r.var = v = m;
                r.writable = m->kind == VK_INPUT;
                continue;
            }
            static const struct { int op; const char *m[8]; int types[8]; int inputs; } k[] = {
                { PLC_OP_TON,  { "IN", "PT", "Q", "ET" }, { 0, 8, 0, 8 }, 2 },
                { PLC_OP_TOF,  { "IN", "PT", "Q", "ET" }, { 0, 8, 0, 8 }, 2 },
                { PLC_OP_TP,   { "IN", "PT", "Q", "ET" }, { 0, 8, 0, 8 }, 2 },
                { PLC_OP_TONR, { "IN", "R", "PT", "Q", "ET" }, { 0, 0, 8, 0, 8 }, 3 },
                { PLC_OP_CTU,  { "CU", "R", "PV", "Q", "CV" }, { 0, 0, 3, 0, 3 }, 3 },
                { PLC_OP_CTD,  { "CD", "LD", "PV", "Q", "CV" }, { 0, 0, 3, 0, 3 }, 3 },
                { PLC_OP_CTUD, { "CU", "CD", "R", "LD", "PV", "QU", "QD", "CV" }, { 0, 0, 0, 0, 3, 0, 0, 3 }, 5 },
                { PLC_OP_RTRIG, { "CLK", "Q" }, { 0, 0 }, 1 },
                { PLC_OP_FTRIG, { "CLK", "Q" }, { 0, 0 }, 1 },
                { PLC_OP_SR,   { "S1", "R", "Q1" }, { 0, 0, 0 }, 2 },
                { PLC_OP_RS,   { "S", "R1", "Q1" }, { 0, 0, 0 }, 2 },
            };
            for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
                if (k[i].op != v->fb) continue;
                for (int m = 0; m < 8 && k[i].m[m]; m++)
                    if (!strcasecmp(path[at], k[i].m[m])) {
                        if (at + 1 < n) break;
                        r.type = k[i].types[m];
                        r.cell = (uint16_t)(v->cell + m);
                        r.writable = m < k[i].inputs;
                        return r;
                    }
            }
            ERR_AT(line, col, "%s has no \"%s\"", v->name, path[at]);
            return r;
        }
        if (at + 1 < n) { ERR_AT(line, col, "%s is not a block, \".%s\" is not possible", v->name, path[at + 1]); return r; }
        if (at == 0 || v->scope == 0) r.writable = v->kind != VK_CONST && (v->kind != VK_INPUT || v->scope != cc->scope_cur);
        r.type = v->type;
        r.cell = v->cell;
        if (v->count) {
            if (!is_ch(cc, '[')) { ERR_AT(line, col, "%s is an array, write %s[index]", v->name, v->name); r.type = VT_ERR; return r; }
            lex_next(cc);
            int il = cc->lx.line, ic = cc->lx.col;
            val_t ix = expr(cc);
            if (!is_ch(cc, ']')) ERR("\"]\" is missing"); else lex_next(cc);
            if (ix.type == VT_INT_LIT) {
                if (ix.i < v->lo || ix.i >= (int64_t)v->lo + v->count) {
                    ERR_AT(il, ic, "index %lld is outside %s[%d..%d]", (long long)ix.i, v->name, v->lo, v->lo + v->count - 1);
                    r.type = VT_ERR;
                    return r;
                }
                r.cell = (uint16_t)(v->cell + (ix.i - v->lo));
            } else if (is_int(ix.type)) {
                r.indexed = true;
                r.count = v->count;
                r.idx = ix.cell;
                if (v->lo) { r.idx = temp_new(cc); emit(cc, PLC_OP_SUB, r.idx, ix.cell, konst_i(cc, v->lo)); }
            } else {
                if (ix.type != VT_ERR) ERR_AT(il, ic, "an array index must be a whole number");
                r.type = VT_ERR;
            }
        } else if (is_ch(cc, '[')) {
            ERR("%s is not an array", v->name);
            r.type = VT_ERR;
        }
        return r;
    }
    if (dio_ref(cc, full, &r)) return r;

    char id[PLC_ID_LEN];
    size_t k = 0;
    for (; full[k] && k < sizeof(id) - 1; k++) id[k] = (char)tolower((unsigned char)full[k]);
    id[k] = '\0';
    bool ok = false;
    const tag_t *t = find_tag(cc, id);
    if (!t && k > 3 && !strcmp(id + k - 3, ".ok")) {
        id[k - 3] = '\0';
        t = find_tag(cc, id);
        ok = t != NULL;
    }
    if (!t) {
        if (n == 1) ERR_AT(line, col, "\"%s\" is not declared", full);
        else        ERR_AT(line, col, "there is no tag \"%s\"", full);
        return r;
    }
    if (t->type < 0) { ERR_AT(line, col, "tag %s is text or an array, it cannot be used in logic", t->id); return r; }
    plc_bind_t *b = bind_get(cc, PLC_B_TAG_IN, t->type, 0, t->id);
    if (!b) return r;
    if (ok) {
        if (b->ok_cell == PLC_NO_CELL) b->ok_cell = cells_new(cc, 1);
        cc->bind_ok_used[b - cc->bind] = true;
        r.type = PLC_T_BOOL;
        r.cell = b->ok_cell;
    } else {
        r.type = t->type;
        r.cell = b->cell;
    }
    return r;
}

/* Register operand: one cell per address and type, REG_IN until something writes it. */
static ref_t reg_reference(cc_t *cc)
{
    ref_t r = { .type = VT_ERR, .cell = T_BASE };
    int line = cc->lx.line, col = cc->lx.col;
    uint32_t a = (uint32_t)cc->lx.i;
    int ty = cc->lx.reg_type;
    snprintf(r.name, sizeof(r.name), "%.63s", cc->lx.text);
    lex_next(cc);
    if (a + (uint32_t)type_words(ty) > 50000U) { ERR_AT(line, col, "%s: past the last register", r.name); return r; }
    plc_bind_t *b = NULL;
    for (uint32_t i = 0; i < cc->n_binds && !b; i++)
        if ((cc->bind[i].kind == PLC_B_REG_IN || cc->bind[i].kind == PLC_B_REG_OUT) &&
            cc->bind[i].addr == a && cc->bind[i].type == ty) b = &cc->bind[i];
    if (!b) b = bind_get(cc, PLC_B_REG_IN, ty, a, NULL);
    if (!b) return r;
    r.type = ty;
    r.cell = b->cell;
    r.reg = b;
    r.writable = true;                            /* checked in ref_write */
    return r;
}

static ref_t operand(cc_t *cc)
{
    return cc->lx.t == T_REG ? reg_reference(cc) : reference(cc);
}

static val_t ref_read(cc_t *cc, const ref_t *r)
{
    if (r->type == VT_ERR) return v_err();
    if (r->type == VT_VOID) { ERR("%s is a block: use one of its outputs, for example %s.Q", r->name, r->name); return v_err(); }
    if (!r->indexed) return v_of(r->type, r->cell);
    uint16_t t = temp_new(cc);
    emit(cc, PLC_OP_LDX, t, r->cell, r->idx);
    emit(cc, PLC_OP_EXT, r->count, 0, 0);
    return v_of(r->type, t);
}

/* Check that r may be written; notes it for the warnings. */
static bool ref_target(cc_t *cc, ref_t *r, int line, int col)
{
    if (r->type == VT_ERR) return false;
    if (r->type == VT_VOID || !r->writable) {
        ERR_AT(line, col, "%s cannot be written%s", r->name,
               r->var ? "" : strchr(r->name, '.') ? ": a tag belongs to its driver, and inputs are read only" : "");
        return false;
    }
    if (r->reg) {
        uint32_t a = r->reg->addr, e = a + (uint32_t)type_words(r->reg->type);
        if (a < 6000) { ERR_AT(line, col, "%s: only registers from 6000 can be written", r->name); return false; }
        if (e > PLC_TAG_BASE) { ERR_AT(line, col, "%s: registers from %u are used for PLC tags", r->name, PLC_TAG_BASE); return false; }
        for (uint32_t i = 0; i < cc->n_tags; i++)
            if (a < cc->tag[i].address + cc->tag[i].words && cc->tag[i].address < e) {
                ERR_AT(line, col, "%s is used by tag %s", r->name, cc->tag[i].id);
                return false;
            }
        for (uint32_t i = 0; i < cc->n_binds; i++) {
            const plc_bind_t *b = &cc->bind[i];
            if (b != r->reg && b->kind == PLC_B_REG_OUT && a < b->addr + (uint32_t)type_words(b->type) && b->addr < e) {
                ERR_AT(line, col, "%s overlaps another register this project writes", r->name);
                return false;
            }
        }
        r->reg->kind = PLC_B_REG_OUT;
    }
    if (r->is_do) cc->writes_do = true;
    if (r->var) {
        if (r->var->kind == VK_GLOBAL && r->var->written && r->var->writer_prog != cc->cur_prog)
            diag(cc, "warning", line, col, "%s is written by two programs; the last one in a scan wins", r->name);
        r->var->written = true;
        r->var->writer_prog = cc->cur_prog;
    }
    return true;
}

static void ref_store(cc_t *cc, ref_t *r, val_t v, int line, int col)
{
    uint16_t src = convert(cc, v, r->type, line, col);
    if (v.computed && r->type == PLC_T_LREAL && v.type != VT_ERR) {
        uint16_t t = temp_new(cc);
        emit(cc, PLC_OP_WF64, t, src, 0);
        src = t;
    }
    if (!r->indexed) { emit(cc, PLC_OP_MOV, r->cell, src, 0); return; }
    emit(cc, PLC_OP_STX, r->cell, src, r->idx);
    emit(cc, PLC_OP_EXT, r->count, 0, 0);
}

/* ===== functions ======================================================= */

typedef enum {
    F_ABS, F_SQRT, F_MIN, F_MAX, F_LIMIT, F_SEL, F_SHL, F_SHR, F_SCALE, F_INRANGE, F_TRUNC, F_CONV,
    F_ADD, F_SUB, F_MUL, F_DIV, F_MOD, F_NEG, F_MOVE, F_AND, F_OR, F_XOR, F_NOT,
    F_EQ, F_NE, F_LT, F_LE, F_GT, F_GE
} fn_t;
typedef struct { const char *name; fn_t fn; int argc; const char *arg[5]; } fndef_t;

static const fndef_t k_fn[] = {
    { "ABS", F_ABS, 1, { "IN" } }, { "SQRT", F_SQRT, 1, { "IN" } },
    { "MIN", F_MIN, 2, { "A", "B" } }, { "MAX", F_MAX, 2, { "A", "B" } },
    { "LIMIT", F_LIMIT, 3, { "MN", "IN", "MX" } }, { "SEL", F_SEL, 3, { "G", "IN0", "IN1" } },
    { "SHL", F_SHL, 2, { "IN", "N" } }, { "SHR", F_SHR, 2, { "IN", "N" } },
    { "SCALE", F_SCALE, 5, { "IN", "IN_MIN", "IN_MAX", "OUT_MIN", "OUT_MAX" } },
    { "INRANGE", F_INRANGE, 3, { "IN", "LO", "HI" } }, { "TRUNC", F_TRUNC, 1, { "IN" } },
    { "ADD", F_ADD, 2, { "A", "B" } }, { "SUB", F_SUB, 2, { "A", "B" } },
    { "MUL", F_MUL, 2, { "A", "B" } }, { "DIV", F_DIV, 2, { "A", "B" } },
    { "MOD", F_MOD, 2, { "A", "B" } }, { "NEG", F_NEG, 1, { "IN" } }, { "MOVE", F_MOVE, 1, { "IN" } },
    { "AND", F_AND, 2, { "A", "B" } }, { "OR", F_OR, 2, { "A", "B" } },
    { "XOR", F_XOR, 2, { "A", "B" } }, { "NOT", F_NOT, 1, { "IN" } },
    { "EQ", F_EQ, 2, { "A", "B" } }, { "NE", F_NE, 2, { "A", "B" } },
    { "LT", F_LT, 2, { "A", "B" } }, { "LE", F_LE, 2, { "A", "B" } },
    { "GT", F_GT, 2, { "A", "B" } }, { "GE", F_GE, 2, { "A", "B" } },
};

static const fndef_t *find_fn(const char *name, int conv[2])
{
    static const fndef_t k_conv = { "conversion", F_CONV, 1, { "IN" } };
    for (size_t i = 0; i < sizeof(k_fn) / sizeof(k_fn[0]); i++)
        if (!strcasecmp(k_fn[i].name, name)) return &k_fn[i];
    const char *to = strcasestr(name, "_TO_");
    if (to && to - name < 8) {
        char from[8];
        snprintf(from, sizeof(from), "%.*s", (int)(to - name), name);
        conv[0] = type_by_name(from);
        conv[1] = type_by_name(to + 4);
        if (conv[0] >= 0 && conv[1] >= 0 && conv[0] != conv[1]) return &k_conv;
    }
    return NULL;
}

static val_t arith(cc_t *cc, fn_t fn, val_t a, val_t b, int line, int col)
{
    if (a.type == VT_ERR || b.type == VT_ERR) return v_err();
    bool add = fn == F_ADD || fn == F_SUB;

    if (is_lit(a.type) && is_lit(b.type)) {       /* fold */
        if (a.type == VT_INT_LIT && b.type == VT_INT_LIT) {
            int64_t x = 0;
            bool bad = false;
            switch (fn) {
            case F_ADD: bad = __builtin_add_overflow(a.i, b.i, &x); break;
            case F_SUB: bad = __builtin_sub_overflow(a.i, b.i, &x); break;
            case F_MUL: bad = __builtin_mul_overflow(a.i, b.i, &x); break;
            case F_DIV: case F_MOD:
                if (b.i == 0) { ERR_AT(line, col, "division by zero"); return v_err(); }
                bad = b.i == -1 && a.i == INT64_MIN;
                if (!bad) x = fn == F_DIV ? a.i / b.i : a.i % b.i;
                break;
            case F_MIN: x = a.i < b.i ? a.i : b.i; break;
            case F_MAX: x = a.i > b.i ? a.i : b.i; break;
            default: break;
            }
            if (bad) { ERR_AT(line, col, "number is too big"); return v_err(); }
            return v_int(x);
        }
        double x = a.type == VT_INT_LIT ? (double)a.i : a.f, y = b.type == VT_INT_LIT ? (double)b.i : b.f, z = 0;
        switch (fn) {
        case F_ADD: z = x + y; break;
        case F_SUB: z = x - y; break;
        case F_MUL: z = x * y; break;
        case F_DIV: if (y == 0) { ERR_AT(line, col, "division by zero"); return v_err(); } z = x / y; break;
        case F_MIN: z = x < y ? x : y; break;
        case F_MAX: z = x > y ? x : y; break;
        default: ERR_AT(line, col, "MOD needs whole numbers"); return v_err();
        }
        if (!isfinite(z)) { ERR_AT(line, col, "number is too big"); return v_err(); }
        return (val_t){ .type = VT_REAL_LIT, .f = z };
    }

    int ty;
    if (a.type == PLC_T_TIME || b.type == PLC_T_TIME) {
        bool mm = fn == F_MIN || fn == F_MAX;
        ty = PLC_T_TIME;
        if ((add || mm) && a.type == PLC_T_TIME && b.type == PLC_T_TIME) { /* ok */ }
        else if (fn == F_MUL && a.type == PLC_T_TIME && is_int(b.type)) b = settle(cc, b);
        else if (fn == F_MUL && b.type == PLC_T_TIME && is_int(a.type)) a = settle(cc, a);
        else if (fn == F_DIV && a.type == PLC_T_TIME && is_int(b.type)) b = settle(cc, b);
        else { ERR_AT(line, col, "this calculation is not possible with TIME"); return v_err(); }
        a.type = b.type = PLC_T_TIME;             /* cells are milliseconds */
    } else {
        ty = common(a, b);
        if (ty == VT_ERR || ty == PLC_T_BOOL) {
            ERR_AT(line, col, "cannot calculate with %s and %s", vt_name(a.type), vt_name(b.type));
            return v_err();
        }
        if (fn == F_MOD && is_flt(ty)) { ERR_AT(line, col, "MOD needs whole numbers"); return v_err(); }
    }
    uint16_t x = convert(cc, a, ty, line, col), y = convert(cc, b, ty, line, col), d = temp_new(cc);
    bool fl = is_flt(ty);
    plc_op_t op = fn == F_ADD ? (fl ? PLC_OP_ADDF : PLC_OP_ADD) : fn == F_SUB ? (fl ? PLC_OP_SUBF : PLC_OP_SUB)
                : fn == F_MUL ? (fl ? PLC_OP_MULF : PLC_OP_MUL) : fn == F_DIV ? (fl ? PLC_OP_DIVF : PLC_OP_DIV)
                : fn == F_MOD ? PLC_OP_MOD : fn == F_MIN ? (fl ? PLC_OP_MINF : PLC_OP_MIN)
                : (fl ? PLC_OP_MAXF : PLC_OP_MAX);
    emit(cc, op, d, x, y);
    if (fn != F_MIN && fn != F_MAX && fn != F_MOD) emit_wrap(cc, ty, d);
    val_t v = v_of(ty, d);
    v.computed = true;
    return v;
}

static val_t compare(cc_t *cc, fn_t fn, val_t a, val_t b, int line, int col)
{
    if (a.type == VT_ERR || b.type == VT_ERR) return v_err();
    int ty = is_lit(a.type) && is_lit(b.type) ? PLC_T_LREAL : common(a, b);
    if (a.type == PLC_T_BOOL || b.type == PLC_T_BOOL) {
        ty = PLC_T_BOOL;
        if (fn != F_EQ && fn != F_NE) { ERR_AT(line, col, "BOOL can only be compared with = and <>"); return v_err(); }
    } else if (a.type == PLC_T_TIME || b.type == PLC_T_TIME) ty = PLC_T_TIME;
    if (ty == VT_ERR) { ERR_AT(line, col, "cannot compare %s with %s", vt_name(a.type), vt_name(b.type)); return v_err(); }
    uint16_t x = convert(cc, a, ty, line, col), y = convert(cc, b, ty, line, col), d = temp_new(cc);
    bool fl = is_flt(ty);
    switch (fn) {
    case F_EQ: emit(cc, fl ? PLC_OP_EQF : PLC_OP_EQ, d, x, y); break;
    case F_NE: emit(cc, fl ? PLC_OP_NEF : PLC_OP_NE, d, x, y); break;
    case F_LT: emit(cc, fl ? PLC_OP_LTF : PLC_OP_LT, d, x, y); break;
    case F_LE: emit(cc, fl ? PLC_OP_LEF : PLC_OP_LE, d, x, y); break;
    case F_GT: emit(cc, fl ? PLC_OP_LTF : PLC_OP_LT, d, y, x); break;
    default:   emit(cc, fl ? PLC_OP_LEF : PLC_OP_LE, d, y, x); break;
    }
    return v_of(PLC_T_BOOL, d);
}

static val_t logic(cc_t *cc, fn_t fn, val_t a, val_t b, int line, int col)
{
    if (a.type == VT_ERR || b.type == VT_ERR) return v_err();
    uint16_t d;
    if (a.type == PLC_T_BOOL || b.type == PLC_T_BOOL) {
        uint16_t x = convert(cc, a, PLC_T_BOOL, line, col), y = convert(cc, b, PLC_T_BOOL, line, col);
        d = temp_new(cc);
        emit(cc, fn == F_AND ? PLC_OP_AND : fn == F_OR ? PLC_OP_OR : PLC_OP_XOR, d, x, y);
        return v_of(PLC_T_BOOL, d);
    }
    if (!is_int(a.type) || !is_int(b.type)) {
        ERR_AT(line, col, "AND, OR and XOR need BOOL or whole numbers, not %s and %s", vt_name(a.type), vt_name(b.type));
        return v_err();
    }
    if (is_lit(a.type) && is_lit(b.type))
        return v_int(fn == F_AND ? a.i & b.i : fn == F_OR ? a.i | b.i : a.i ^ b.i);
    int ty = common(a, b);
    uint16_t x = convert(cc, a, ty, line, col), y = convert(cc, b, ty, line, col);
    d = temp_new(cc);
    emit(cc, fn == F_AND ? PLC_OP_BAND : fn == F_OR ? PLC_OP_BOR : PLC_OP_BXOR, d, x, y);
    emit_wrap(cc, ty, d);
    return v_of(ty, d);
}

static val_t logic_not(cc_t *cc, val_t a, int line, int col)
{
    if (a.type == VT_ERR) return a;
    if (a.type == VT_INT_LIT && (a.i == 0 || a.i == 1)) return v_int(!a.i);
    uint16_t d;
    if (a.type == PLC_T_BOOL) { d = temp_new(cc); emit(cc, PLC_OP_NOT, d, a.cell, 0); return v_of(PLC_T_BOOL, d); }
    if (is_int(a.type) && !is_lit(a.type)) {
        d = temp_new(cc);
        emit(cc, PLC_OP_BNOT, d, a.cell, 0);
        emit_wrap(cc, a.type, d);
        return v_of(a.type, d);
    }
    ERR_AT(line, col, "NOT needs BOOL or a whole number, not %s", vt_name(a.type));
    return v_err();
}

static val_t negate(cc_t *cc, val_t a, int line, int col)
{
    if (a.type == VT_ERR) return a;
    if (a.type == VT_INT_LIT) { a.i = (int64_t)(0 - (uint64_t)a.i); return a; }
    if (a.type == VT_REAL_LIT) { a.f = -a.f; return a; }
    if (a.type == PLC_T_BOOL) { ERR_AT(line, col, "a BOOL has no sign, use NOT"); return v_err(); }
    int ty = a.type == PLC_T_UINT ? PLC_T_DINT : a.type == PLC_T_UDINT ? PLC_T_LINT : a.type;
    uint16_t d = temp_new(cc);
    emit(cc, is_flt(ty) ? PLC_OP_NEGF : PLC_OP_NEG, d, a.cell, 0);
    emit_wrap(cc, ty, d);
    val_t v = v_of(ty, d);
    v.computed = true;
    return v;
}

static val_t call_fn(cc_t *cc, const fndef_t *f, const int conv[2], val_t *a, int line, int col)
{
    for (int i = 0; i < f->argc; i++)
        if (a[i].type == VT_ERR) return v_err();
    switch (f->fn) {
    case F_ADD: case F_SUB: case F_MUL: case F_DIV: case F_MOD: case F_MIN: case F_MAX:
        return arith(cc, f->fn, a[0], a[1], line, col);
    case F_EQ: case F_NE: case F_LT: case F_LE: case F_GT: case F_GE:
        return compare(cc, f->fn, a[0], a[1], line, col);
    case F_AND: case F_OR: case F_XOR:
        return logic(cc, f->fn, a[0], a[1], line, col);
    case F_NOT:  return logic_not(cc, a[0], line, col);
    case F_NEG:  return negate(cc, a[0], line, col);
    case F_MOVE: return a[0];
    case F_ABS: {
        val_t v = settle(cc, a[0]);
        if (!is_int(v.type) && !is_flt(v.type) && v.type != PLC_T_TIME) break;
        uint16_t d = temp_new(cc);
        emit(cc, is_flt(v.type) ? PLC_OP_ABSF : PLC_OP_ABS, d, v.cell, 0);
        emit_wrap(cc, v.type, d);
        return v_of(v.type, d);
    }
    case F_SQRT: {
        if (!is_int(a[0].type) && !is_flt(a[0].type)) break;
        int ty = a[0].type == PLC_T_REAL ? PLC_T_REAL : PLC_T_LREAL;
        uint16_t x = convert(cc, a[0], ty, line, col), d = temp_new(cc);
        emit(cc, PLC_OP_SQRT, d, x, 0);
        emit_wrap(cc, ty, d);
        return v_of(ty, d);
    }
    case F_LIMIT: {
        val_t lo = arith(cc, F_MAX, a[1], a[0], line, col);
        return arith(cc, F_MIN, lo, a[2], line, col);
    }
    case F_INRANGE: {
        val_t x = compare(cc, F_GE, a[0], a[1], line, col), y = compare(cc, F_LE, a[0], a[2], line, col);
        return logic(cc, F_AND, x, y, line, col);
    }
    case F_SEL: {
        uint16_t g = convert(cc, a[0], PLC_T_BOOL, line, col);
        if (is_lit(a[1].type) && is_lit(a[2].type)) a[1] = settle(cc, a[1]);
        int ty = common(a[1], a[2]);
        if (ty == VT_ERR) break;
        uint16_t x = convert(cc, a[1], ty, line, col), y = convert(cc, a[2], ty, line, col), d = temp_new(cc);
        emit(cc, PLC_OP_MOV, d, x, 0);
        uint32_t j = emit(cc, PLC_OP_JZ, 0, g, 0);
        emit(cc, PLC_OP_MOV, d, y, 0);
        cc->code[j].d = (uint16_t)cc->n_code;
        return v_of(ty, d);
    }
    case F_SHL: case F_SHR: {
        val_t v = settle(cc, a[0]), n = settle(cc, a[1]);
        if (!is_int(v.type) || !is_int(n.type)) break;
        uint16_t src = v.cell, d = temp_new(cc);
        if (f->fn == F_SHR && (v.type == PLC_T_INT || v.type == PLC_T_DINT)) {   /* bits, not sign */
            src = temp_new(cc);
            emit(cc, v.type == PLC_T_INT ? PLC_OP_WU16 : PLC_OP_WU32, src, v.cell, 0);
        }
        emit(cc, f->fn == F_SHL ? PLC_OP_SHL : PLC_OP_SHR, d, src, n.cell);
        emit_wrap(cc, v.type, d);
        return v_of(v.type, d);
    }
    case F_SCALE: {                               /* OUT_MIN + (IN - IN_MIN) * (OUT_MAX - OUT_MIN) / (IN_MAX - IN_MIN) */
        uint16_t c[5];
        for (int i = 0; i < 5; i++) c[i] = convert(cc, a[i], PLC_T_LREAL, line, col);
        uint16_t x = temp_new(cc), y = temp_new(cc), z = temp_new(cc);
        emit(cc, PLC_OP_SUBF, x, c[0], c[1]);
        emit(cc, PLC_OP_SUBF, y, c[4], c[3]);
        emit(cc, PLC_OP_MULF, x, x, y);
        emit(cc, PLC_OP_SUBF, z, c[2], c[1]);
        emit(cc, PLC_OP_DIVF, x, x, z);
        emit(cc, PLC_OP_ADDF, x, x, c[3]);
        val_t v = v_of(PLC_T_LREAL, x);
        v.computed = true;
        return v;
    }
    case F_TRUNC: {
        if (!is_flt(a[0].type)) break;
        uint16_t x = convert(cc, a[0], PLC_T_LREAL, line, col), d = temp_new(cc);
        emit(cc, PLC_OP_TRUNC, d, x, 0);
        emit(cc, PLC_OP_MIN, d, d, konst_i(cc, INT32_MAX));
        emit(cc, PLC_OP_MAX, d, d, konst_i(cc, INT32_MIN));
        return v_of(PLC_T_DINT, d);
    }
    case F_CONV: {
        int from = conv[0], to = conv[1];
        uint16_t x = convert(cc, a[0], from, line, col), d = temp_new(cc);
        if (from == VT_ERR) return v_err();
        bool ff = is_flt(from), tf = is_flt(to);
        if (to == PLC_T_BOOL) {
            emit(cc, ff ? PLC_OP_NEF : PLC_OP_NE, d, x, ff ? konst_f(cc, 0) : konst_i(cc, 0));
        } else if (tf) {
            emit(cc, ff ? PLC_OP_MOV : PLC_OP_I2F, d, x, 0);
            if (to == PLC_T_REAL) emit(cc, PLC_OP_WF32, d, d, 0);
        } else if (ff) {                          /* round, and stay inside the type */
            emit(cc, PLC_OP_F2I, d, x, 0);
            if (to != PLC_T_LINT && to != PLC_T_TIME) {
                emit(cc, PLC_OP_MIN, d, d, konst_i(cc, k_max[to]));
                emit(cc, PLC_OP_MAX, d, d, konst_i(cc, k_min[to]));
            }
        } else {
            emit(cc, PLC_OP_MOV, d, x, 0);
            emit_wrap(cc, to, d);
        }
        return v_of(to, d);
    }
    }
    ERR_AT(line, col, "%s cannot be used with %s", f->name, vt_name(a[0].type));
    return v_err();
}

/* ===== expressions ===================================================== */

static val_t unary(cc_t *cc);

static val_t primary(cc_t *cc)
{
    lex_t *lx = &cc->lx;
    int line = lx->line, col = lx->col;
    val_t v;
    switch ((int)lx->t) {
    case T_INT:  v = v_int(lx->i); lex_next(cc); return v;
    case T_REAL: v = (val_t){ .type = VT_REAL_LIT, .f = lx->f }; lex_next(cc); return v;
    case T_TIME: v = v_of(PLC_T_TIME, konst_i(cc, lx->i)); lex_next(cc); return v;
    case T_REG: {
        ref_t r = reg_reference(cc);
        return ref_read(cc, &r);
    }
    case T_IDENT: {
        if (is_kw(cc, "TRUE") || is_kw(cc, "FALSE")) {
            v = v_of(PLC_T_BOOL, konst_i(cc, is_kw(cc, "TRUE")));
            lex_next(cc);
            return v;
        }
        int conv[2] = { 0, 0 };
        const fndef_t *f = find_fn(lx->text, conv);
        const char *q = lx->p;
        while (*q == ' ' || *q == '\t') q++;
        if (f && *q == '(') {
            lex_next(cc);
            lex_next(cc);
            val_t a[5];
            int n = 0;
            while (!is_ch(cc, ')')) {
                int al = lx->line, ac = lx->col;
                val_t x = expr(cc);
                if (n < 5) a[n] = x;
                n++;
                if (is_ch(cc, ',')) { lex_next(cc); continue; }
                if (!is_ch(cc, ')')) { ERR_AT(al, ac, "\")\" is missing after the values of %s", f->name); return v_err(); }
            }
            lex_next(cc);
            if (n != f->argc) { ERR_AT(line, col, "%s needs %d value%s", f->name, f->argc, f->argc == 1 ? "" : "s"); return v_err(); }
            return call_fn(cc, f, conv, a, line, col);
        }
        ref_t r = reference(cc);
        if (r.type != VT_ERR && is_ch(cc, '(')) {
            ERR_AT(line, col, "%s: call a block in a line of its own, then use %s.Q", r.name, r.name);
            return v_err();
        }
        return ref_read(cc, &r);
    }
    }
    if (is_ch(cc, '(')) {
        lex_next(cc);
        v = expr(cc);
        if (!is_ch(cc, ')')) { ERR("\")\" is missing before \"%s\"", tok_text(cc)); return v_err(); }
        lex_next(cc);
        return v;
    }
    ERR_AT(line, col, "a value is needed, not \"%s\"", tok_text(cc));
    if (lx->t == T_BAD) lex_next(cc);
    return v_err();
}

static val_t unary(cc_t *cc)
{
    int line = cc->lx.line, col = cc->lx.col;
    if (++cc->depth > MAX_DEPTH) {
        ERR("nested too deeply");
        cc->depth--;
        while (cc->lx.t != T_EOF && !is_ch(cc, ';')) lex_next(cc);
        return v_err();
    }
    val_t v;
    if (is_kw(cc, "NOT")) { lex_next(cc); v = logic_not(cc, unary(cc), line, col); }
    else if (is_ch(cc, '-')) { lex_next(cc); v = negate(cc, unary(cc), line, col); }
    else if (is_ch(cc, '+')) { lex_next(cc); v = unary(cc); }
    else v = primary(cc);
    cc->depth--;
    return v;
}

/* Precedence, lowest first: OR, XOR, AND, = <>, < > <= >=, + -, * / MOD */
static int binop(cc_t *cc, fn_t *fn)
{
    if (is_kw(cc, "OR"))  { *fn = F_OR;  return 1; }
    if (is_kw(cc, "XOR")) { *fn = F_XOR; return 2; }
    if (is_kw(cc, "AND") || is_ch(cc, '&')) { *fn = F_AND; return 3; }
    if (is_ch(cc, '='))   { *fn = F_EQ;  return 4; }
    if (cc->lx.t == T_NE) { *fn = F_NE;  return 4; }
    if (is_ch(cc, '<'))   { *fn = F_LT;  return 5; }
    if (is_ch(cc, '>'))   { *fn = F_GT;  return 5; }
    if (cc->lx.t == T_LE) { *fn = F_LE;  return 5; }
    if (cc->lx.t == T_GE) { *fn = F_GE;  return 5; }
    if (is_ch(cc, '+'))   { *fn = F_ADD; return 6; }
    if (is_ch(cc, '-'))   { *fn = F_SUB; return 6; }
    if (is_ch(cc, '*'))   { *fn = F_MUL; return 7; }
    if (is_ch(cc, '/'))   { *fn = F_DIV; return 7; }
    if (is_kw(cc, "MOD")) { *fn = F_MOD; return 7; }
    return 0;
}

static val_t expr_prec(cc_t *cc, int min)
{
    val_t a = unary(cc);
    for (;;) {
        fn_t fn;
        int p = binop(cc, &fn), line = cc->lx.line, col = cc->lx.col;
        if (cc->lx.t == T_POW) { ERR("** is not supported, use multiplication or SQRT"); lex_next(cc); (void)unary(cc); a = v_err(); continue; }
        if (p == 0 || p < min) return a;
        lex_next(cc);
        if (++cc->depth > MAX_DEPTH) { ERR("nested too deeply"); cc->depth--; return v_err(); }
        val_t b = expr_prec(cc, p + 1);
        cc->depth--;
        if (fn == F_AND || fn == F_OR || fn == F_XOR) a = logic(cc, fn, a, b, line, col);
        else if (fn >= F_EQ) a = compare(cc, fn, a, b, line, col);
        else a = arith(cc, fn, a, b, line, col);
    }
}

static val_t expr(cc_t *cc) { return expr_prec(cc, 1); }

static uint16_t bool_expr(cc_t *cc, const char *what)
{
    int line = cc->lx.line, col = cc->lx.col;
    val_t v = expr(cc);
    if (v.type == VT_ERR) return T_BASE;
    if (v.type != PLC_T_BOOL) {
        ERR_AT(line, col, "%s needs a condition (BOOL), this is %s", what, vt_name(v.type));
        return T_BASE;
    }
    return v.cell;
}

/* ===== statements ====================================================== */

static void statements(cc_t *cc, const char *const *end);
static void user_block(cc_t *cc, var_t *inst);

static void skip_stmt(cc_t *cc)
{
    while (cc->lx.t != T_EOF && !is_ch(cc, ';')) {
        static const char *const kw[] = { "END_IF", "END_CASE", "END_FOR", "END_WHILE", "END_REPEAT", "ELSE", "ELSIF", "UNTIL" };
        for (size_t i = 0; i < sizeof(kw) / sizeof(kw[0]); i++)
            if (is_kw(cc, kw[i])) return;
        lex_next(cc);
    }
    if (is_ch(cc, ';')) lex_next(cc);
}

static void need(cc_t *cc, char c)
{
    if (is_ch(cc, c)) { lex_next(cc); return; }
    ERR("\"%c\" is missing before \"%s\"", c, tok_text(cc));
    skip_stmt(cc);
}
static bool need_kw(cc_t *cc, const char *kw)
{
    if (is_kw(cc, kw)) { lex_next(cc); return true; }
    ERR("%s is missing before \"%s\"", kw, tok_text(cc));
    return false;
}

/* Jump chains: unresolved jumps are linked through d (0xFFFF ends). */
static void chain_add(cc_t *cc, int *chain, uint32_t at)
{
    cc->code[at].d = (uint16_t)(*chain < 0 ? 0xFFFF : *chain);
    *chain = (int)at;
}
static void chain_fix(cc_t *cc, int chain, uint32_t target)
{
    while (chain >= 0 && chain != 0xFFFF) {
        int next = cc->code[chain].d;
        cc->code[chain].d = (uint16_t)target;
        chain = next;
    }
}

static int loop_enter(cc_t *cc)
{
    if (cc->n_loop >= MAX_DEPTH) { ERR("nested too deeply"); return -1; }
    cc->loop_exit[cc->n_loop] = -1;
    return cc->n_loop++;
}
static void loop_leave(cc_t *cc, int l)
{
    if (l < 0) return;
    chain_fix(cc, cc->loop_exit[l], cc->n_code);
    cc->n_loop = l;
}

static void st_if(cc_t *cc)
{
    static const char *const end[] = { "ELSIF", "ELSE", "END_IF", NULL };
    int out = -1;
    for (;;) {
        uint16_t c = bool_expr(cc, "IF");
        need_kw(cc, "THEN");
        uint32_t jz = emit(cc, PLC_OP_JZ, 0, c, 0);
        statements(cc, end);
        bool more = is_kw(cc, "ELSIF") || is_kw(cc, "ELSE");
        if (more) chain_add(cc, &out, emit(cc, PLC_OP_JMP, 0, 0, 0));
        cc->code[jz].d = (uint16_t)cc->n_code;
        if (is_kw(cc, "ELSIF")) { lex_next(cc); cc->cur_line = cc->lx.line; continue; }
        if (is_kw(cc, "ELSE")) { lex_next(cc); statements(cc, end + 2); }
        break;
    }
    chain_fix(cc, out, cc->n_code);
    need_kw(cc, "END_IF");
}

static bool case_label(cc_t *cc, int64_t *v)
{
    bool neg = is_ch(cc, '-');
    if (neg) lex_next(cc);
    if (cc->lx.t != T_INT) { ERR("CASE needs whole numbers as labels, not \"%s\"", tok_text(cc)); return false; }
    *v = neg ? -cc->lx.i : cc->lx.i;
    lex_next(cc);
    return true;
}

static void st_case(cc_t *cc)
{
    static const char *const end[] = { "ELSE", "END_CASE", NULL };
    int line = cc->lx.line, col = cc->lx.col;
    val_t s = settle(cc, expr(cc));
    if (s.type != VT_ERR && !is_int(s.type)) { ERR_AT(line, col, "CASE needs a whole number, this is %s", vt_name(s.type)); s = v_err(); }
    uint16_t sel = cells_new(cc, 1);              /* not a temporary: lives across statements */
    emit(cc, PLC_OP_MOV, sel, s.cell, 0);
    need_kw(cc, "OF");
    int out = -1;
    const char *last = NULL;
    while (!is_kw(cc, "ELSE") && !is_kw(cc, "END_CASE") && cc->lx.t != T_EOF) {
        if (cc->lx.p == last) lex_next(cc);       /* always move on after an error */
        last = cc->lx.p;
        cc->cur_line = cc->lx.line;
        uint16_t hit = temp_new(cc);
        emit(cc, PLC_OP_MOV, hit, konst_i(cc, 0), 0);
        for (;;) {
            int64_t a, b;
            if (!case_label(cc, &a)) { skip_stmt(cc); break; }
            b = a;
            if (cc->lx.t == T_RANGE) { lex_next(cc); if (!case_label(cc, &b)) break; }
            if (b < a) ERR("the range %lld..%lld is empty", (long long)a, (long long)b);
            uint16_t t = temp_new(cc);
            if (a == b) emit(cc, PLC_OP_EQ, t, sel, konst_i(cc, a));
            else {
                uint16_t u = temp_new(cc);
                emit(cc, PLC_OP_LE, t, konst_i(cc, a), sel);
                emit(cc, PLC_OP_LE, u, sel, konst_i(cc, b));
                emit(cc, PLC_OP_AND, t, t, u);
            }
            emit(cc, PLC_OP_OR, hit, hit, t);
            if (is_ch(cc, ',')) { lex_next(cc); continue; }
            break;
        }
        if (!is_ch(cc, ':')) { ERR("\":\" is missing after the CASE label"); skip_stmt(cc); continue; }
        lex_next(cc);
        uint32_t jz = emit(cc, PLC_OP_JZ, 0, hit, 0);
        /* statements up to the next label, which starts with a number */
        while (!(cc->lx.t == T_INT || is_ch(cc, '-') || is_kw(cc, "ELSE") || is_kw(cc, "END_CASE") || cc->lx.t == T_EOF)) {
            static const char *const one[] = { "ELSE", "END_CASE", "\1", NULL };
            statements(cc, one);
        }
        chain_add(cc, &out, emit(cc, PLC_OP_JMP, 0, 0, 0));
        cc->code[jz].d = (uint16_t)cc->n_code;
    }
    if (is_kw(cc, "ELSE")) { lex_next(cc); statements(cc, end + 1); }
    chain_fix(cc, out, cc->n_code);
    need_kw(cc, "END_CASE");
}

static void st_for(cc_t *cc)
{
    static const char *const end[] = { "END_FOR", NULL };
    int line = cc->lx.line, col = cc->lx.col;
    if (cc->lx.t != T_IDENT) { ERR("FOR needs a variable, not \"%s\"", tok_text(cc)); skip_stmt(cc); return; }
    ref_t r = reference(cc);
    if (r.type != VT_ERR && (!is_int(r.type) || r.indexed)) { ERR_AT(line, col, "FOR needs a whole-number variable"); r.type = VT_ERR; }
    bool ok = ref_target(cc, &r, line, col);
    if (cc->lx.t != T_ASSIGN) { ERR("\":=\" is missing in FOR"); skip_stmt(cc); return; }
    lex_next(cc);
    val_t from = expr(cc);
    if (ok) ref_store(cc, &r, from, line, col);
    need_kw(cc, "TO");
    int tl = cc->lx.line, tc = cc->lx.col;
    val_t to = expr(cc);
    uint16_t limit = cells_new(cc, 1);
    emit(cc, PLC_OP_MOV, limit, convert(cc, to, PLC_T_LINT, tl, tc), 0);
    int64_t step = 1;
    if (is_kw(cc, "BY")) {
        lex_next(cc);
        bool neg = is_ch(cc, '-');
        if (neg) lex_next(cc);
        if (cc->lx.t != T_INT || cc->lx.i == 0) ERR("BY needs a whole number that is not 0");
        else step = neg ? -cc->lx.i : cc->lx.i;
        lex_next(cc);
    }
    need_kw(cc, "DO");
    double mult = cc->mult, times = 1;
    if (from.type == VT_INT_LIT && to.type == VT_INT_LIT) {
        times = floor((double)(to.i - from.i) / (double)step) + 1;
        if (times < 0) times = 0;
        if (times > 1e6) times = 1e6;
    } else cc->open_loop = true;
    uint32_t top = cc->n_code;
    uint16_t t = temp_new(cc);
    emit(cc, PLC_OP_LE, t, step > 0 ? r.cell : limit, step > 0 ? limit : r.cell);
    int l = loop_enter(cc);
    uint32_t jz = emit(cc, PLC_OP_JZ, 0, t, 0);
    if (l >= 0) chain_add(cc, &cc->loop_exit[l], jz);
    cc->mult = mult * times;
    statements(cc, end);
    /* add in 64 bits and leave before the variable could overflow its type */
    if (ok) {
        uint16_t nx = temp_new(cc), in = temp_new(cc);
        emit(cc, PLC_OP_ADD, nx, r.cell, konst_i(cc, step));
        emit(cc, PLC_OP_LE, in, step > 0 ? nx : limit, step > 0 ? limit : nx);
        uint32_t j2 = emit(cc, PLC_OP_JZ, 0, in, 0);
        if (l >= 0) chain_add(cc, &cc->loop_exit[l], j2);
        emit(cc, PLC_OP_MOV, r.cell, nx, 0);
    }
    emit(cc, PLC_OP_JMP, top, 0, 0);
    cc->mult = mult;
    loop_leave(cc, l);
    need_kw(cc, "END_FOR");
}

static void st_while(cc_t *cc)
{
    static const char *const end[] = { "END_WHILE", NULL };
    uint32_t top = cc->n_code;
    uint16_t c = bool_expr(cc, "WHILE");
    need_kw(cc, "DO");
    int l = loop_enter(cc);
    uint32_t jz = emit(cc, PLC_OP_JZ, 0, c, 0);
    if (l >= 0) chain_add(cc, &cc->loop_exit[l], jz);
    cc->open_loop = true;
    statements(cc, end);
    emit(cc, PLC_OP_JMP, top, 0, 0);
    loop_leave(cc, l);
    need_kw(cc, "END_WHILE");
}

static void st_repeat(cc_t *cc)
{
    static const char *const end[] = { "UNTIL", NULL };
    uint32_t top = cc->n_code;
    int l = loop_enter(cc);
    cc->open_loop = true;
    statements(cc, end);
    if (need_kw(cc, "UNTIL")) {
        uint16_t c = bool_expr(cc, "UNTIL");
        emit(cc, PLC_OP_JZ, top, c, 0);
    }
    loop_leave(cc, l);
    need_kw(cc, "END_REPEAT");
}

/* inst(IN := x, PT := T#5s, Q => y); */
static void st_call(cc_t *cc, ref_t *r)
{
    var_t *v = r->var;
    struct { ref_t dst; int line, col; char m[VNAME]; } out[16];
    int n_out = 0;
    lex_next(cc);
    while (!is_ch(cc, ')') && cc->lx.t != T_EOF) {
        int line = cc->lx.line, col = cc->lx.col;
        char m[VNAME];
        if (cc->lx.t != T_IDENT) { ERR("write the input by name, for example %s(IN := x)", v->name); skip_stmt(cc); return; }
        snprintf(m, sizeof(m), "%.31s", cc->lx.text);
        lex_next(cc);
        if (cc->lx.t != T_ASSIGN && cc->lx.t != T_ARROW) {
            ERR_AT(line, col, "write the input by name, for example %s(IN := x)", v->name);
            skip_stmt(cc);
            return;
        }
        /* member lookup through the normal path */
        char src[PLC_ID_LEN + VNAME + 8];
        snprintf(src, sizeof(src), "%.63s.%s", r->name, m);
        lex_t keep = cc->lx;
        lex_t sub;
        lex_init(&sub, src);
        cc->lx = sub;
        lex_next(cc);
        cc->lx.line = line;
        cc->lx.col = col;
        ref_t mem = reference(cc);
        cc->lx = keep;
        if (cc->lx.t == T_ASSIGN) {
            lex_next(cc);
            int vl = cc->lx.line, vc = cc->lx.col;
            val_t x = expr(cc);
            if (mem.type != VT_ERR) {
                if (!mem.writable) ERR_AT(line, col, "%s is an output, use %s => variable", m, m);
                else ref_store(cc, &mem, x, vl, vc);
            }
        } else {
            lex_next(cc);
            int vl = cc->lx.line, vc = cc->lx.col;
            ref_t dst = operand(cc);
            if (mem.type != VT_ERR && n_out < 16) {
                out[n_out].dst = dst;
                out[n_out].line = vl;
                out[n_out].col = vc;
                snprintf(out[n_out++].m, VNAME, "%s", m);
            }
        }
        if (is_ch(cc, ',')) lex_next(cc);
        else if (!is_ch(cc, ')')) { ERR("\",\" or \")\" is missing before \"%s\"", tok_text(cc)); skip_stmt(cc); return; }
    }
    lex_next(cc);
    if (v->inner >= 0) user_block(cc, v);
    else emit(cc, (plc_op_t)v->fb, 0, v->cell, 0);
    for (int i = 0; i < n_out; i++) {
        char src[PLC_ID_LEN + VNAME + 8];
        snprintf(src, sizeof(src), "%.63s.%s", r->name, out[i].m);
        lex_t keep = cc->lx;
        lex_init(&cc->lx, src);
        lex_next(cc);
        ref_t mem = reference(cc);
        cc->lx = keep;
        if (ref_target(cc, &out[i].dst, out[i].line, out[i].col))
            ref_store(cc, &out[i].dst, ref_read(cc, &mem), out[i].line, out[i].col);
    }
    need(cc, ';');
}

static void statement(cc_t *cc)
{
    int line = cc->lx.line, col = cc->lx.col;
    cc->cur_line = line;
    cc->n_temp = 0;
    if (is_ch(cc, ';')) { lex_next(cc); return; }
    if (is_kw(cc, "IF"))     { lex_next(cc); st_if(cc); if (is_ch(cc, ';')) lex_next(cc); return; }
    if (is_kw(cc, "CASE"))   { lex_next(cc); st_case(cc); if (is_ch(cc, ';')) lex_next(cc); return; }
    if (is_kw(cc, "FOR"))    { lex_next(cc); st_for(cc); if (is_ch(cc, ';')) lex_next(cc); return; }
    if (is_kw(cc, "WHILE"))  { lex_next(cc); st_while(cc); if (is_ch(cc, ';')) lex_next(cc); return; }
    if (is_kw(cc, "REPEAT")) { lex_next(cc); st_repeat(cc); if (is_ch(cc, ';')) lex_next(cc); return; }
    if (is_kw(cc, "EXIT")) {
        lex_next(cc);
        if (cc->n_loop == 0) ERR_AT(line, col, "EXIT is only possible inside a loop");
        else chain_add(cc, &cc->loop_exit[cc->n_loop - 1], emit(cc, PLC_OP_JMP, 0, 0, 0));
        need(cc, ';');
        return;
    }
    if (is_kw(cc, "RETURN")) {
        lex_next(cc);
        chain_add(cc, &cc->ret_chain, emit(cc, PLC_OP_JMP, 0, 0, 0));
        need(cc, ';');
        return;
    }
    if (is_kw(cc, "VAR") || is_kw(cc, "VAR_INPUT") || is_kw(cc, "PROGRAM")) {
        ERR_AT(line, col, "declare variables in the Variables table, not in the text");
        while (cc->lx.t != T_EOF && !is_kw(cc, "END_VAR")) lex_next(cc);
        if (cc->lx.t != T_EOF) lex_next(cc);
        return;
    }
    if (cc->lx.t != T_IDENT && cc->lx.t != T_REG) {
        ERR_AT(line, col, "\"%s\" is not the start of a statement", tok_text(cc));
        lex_next(cc);
        skip_stmt(cc);
        return;
    }
    ref_t r = operand(cc);
    if (r.type == VT_VOID && is_ch(cc, '(')) { st_call(cc, &r); return; }
    if (cc->lx.t != T_ASSIGN) {
        if (r.type != VT_ERR) ERR("\":=\" is missing before \"%s\"", tok_text(cc));
        skip_stmt(cc);
        return;
    }
    lex_next(cc);
    bool ok = ref_target(cc, &r, line, col);
    int vl = cc->lx.line, vc = cc->lx.col;
    val_t v = expr(cc);
    if (ok) ref_store(cc, &r, v, vl, vc);
    need(cc, ';');
}

/* Up to one of the end words. "\1" = after one statement (CASE branches). */
static void statements(cc_t *cc, const char *const *end)
{
    if (++cc->depth > MAX_DEPTH) {
        ERR("nested too deeply");
        while (cc->lx.t != T_EOF) lex_next(cc);
        cc->depth--;
        return;
    }
    while (cc->lx.t != T_EOF) {
        bool one = false;
        for (const char *const *e = end; e && *e; e++) {
            if (**e == '\1') { one = true; continue; }
            if (is_kw(cc, *e)) { cc->depth--; return; }
        }
        const char *before = cc->lx.p;
        tok_t bt = cc->lx.t;
        if (cc->lx.t == T_IDENT && (!strncasecmp(cc->lx.text, "END_", 4) || is_kw(cc, "ELSE") || is_kw(cc, "ELSIF") || is_kw(cc, "UNTIL"))) {
            ERR("\"%s\" does not belong here", cc->lx.text);
            lex_next(cc);
            if (is_ch(cc, ';')) lex_next(cc);
            continue;
        }
        statement(cc);
        if (cc->lx.p == before && cc->lx.t == bt && cc->lx.t != T_EOF) lex_next(cc);   /* always move on */
        if (one) break;
    }
    cc->depth--;
}

/* ===== ladder ========================================================== */

static void text_start(cc_t *cc, const char *s)
{
    lex_init(&cc->lx, s);
    cc->lx.cur_line = cc->cur_line;
    lex_next(cc);
}

/* Operand text of a ladder element as a value. */
static val_t text_value(cc_t *cc, const char *s, const char *what)
{
    if (!s || !*s) { cc->lx.col = 0; ERR("%s is missing", what); return v_err(); }
    text_start(cc, s);
    val_t v = expr(cc);
    if (v.type != VT_ERR && cc->lx.t != T_EOF) { ERR("%s: \"%s\" is not expected here", what, tok_text(cc)); return v_err(); }
    cc->lx.col = 0;
    return v;
}

static bool text_ref(cc_t *cc, const char *s, const char *what, ref_t *r)
{
    r->type = VT_ERR;
    if (!s || !*s) { cc->lx.col = 0; ERR("%s is missing", what); return false; }
    text_start(cc, s);
    if (cc->lx.t != T_IDENT && cc->lx.t != T_REG) { ERR("%s: \"%s\" is not a variable", what, s); return false; }
    *r = operand(cc);
    if (r->type != VT_ERR && cc->lx.t != T_EOF) { ERR("%s: \"%s\" is not expected here", what, tok_text(cc)); r->type = VT_ERR; }
    cc->lx.col = 0;
    return r->type != VT_ERR;
}

static uint16_t probe_new(cc_t *cc, const char *id)
{
    uint16_t c = cells_new(cc, 1);
    if (id && *id && cc->probe_prog) json_object_object_add(cc->probe_prog, id, json_object_new_int(c));
    return c;
}

static bool text_bool(cc_t *cc, const char *s, const char *what, uint16_t *cell)
{
    val_t v = text_value(cc, s, what);
    *cell = T_BASE;
    if (v.type == VT_ERR) return false;
    if (v.type == VT_INT_LIT) { *cell = convert(cc, v, PLC_T_BOOL, cc->cur_line, 0); return true; }
    if (v.type != PLC_T_BOOL) { ERR("%s needs BOOL: %s is %s", what, s, vt_name(v.type)); return false; }
    *cell = v.cell;
    return true;
}

static void ld_out(cc_t *cc, struct json_object *outs, const char *key, val_t v)
{
    const char *s = jstr(outs, key, "");
    ref_t r;
    if (!*s) return;
    if (text_ref(cc, s, key, &r) && ref_target(cc, &r, cc->cur_line, 0)) ref_store(cc, &r, v, cc->cur_line, 0);
}

/* Returns the power leaving the box. */
static uint16_t ld_box(cc_t *cc, struct json_object *e, uint16_t in, const char *id)
{
    const char *fn = jstr(e, "fn", "");
    struct json_object *ins = jget(e, "in", json_type_object), *outs = jget(e, "out", json_type_object);
    uint16_t pr = probe_new(cc, id);

    int conv[2];
    const fndef_t *f = find_fn(fn, conv);
    if (f) {
        bool test = f->fn >= F_EQ || f->fn == F_INRANGE;
        val_t a[5];
        uint32_t jz = 0;
        if (!test) jz = emit(cc, PLC_OP_JZ, 0, in, 0);
        for (int i = 0; i < f->argc; i++) a[i] = text_value(cc, jstr(ins, f->arg[i], ""), f->arg[i]);
        val_t v = call_fn(cc, f, conv, a, cc->cur_line, 0);
        if (test) {
            if (v.type == VT_ERR) v.cell = T_BASE;
            emit(cc, PLC_OP_AND, pr, in, v.cell);
            return pr;
        }
        if (!*jstr(outs, "OUT", "")) { cc->lx.col = 0; ERR("OUT is missing"); }
        else if (v.type != VT_ERR) ld_out(cc, outs, "OUT", v);
        cc->code[jz].d = (uint16_t)cc->n_code;
        emit(cc, PLC_OP_MOV, pr, in, 0);
        return pr;
    }

    const char *name = jstr(e, "inst", "");
    if (!*name) { cc->lx.col = 0; ERR("%s needs a name (instance)", *fn ? fn : "block"); return pr; }
    var_t *v = find_in(cc, cc->scope_cur, name);
    if (!v && !cc->in_block) v = find_in(cc, 0, name);
    if (!v || (!v->fb && v->inner < 0)) { cc->lx.col = 0; ERR("\"%s\" is not declared as %s", name, fn); return pr; }
    v->read = v->written = true;

    if (v->inner >= 0) {                          /* own block: runs while it has power */
        struct json_object *bj = cc->blocks[v->block];
        if (strcasecmp(jstr(bj, "name", ""), fn)) ERR("%s is a %s, not a %s", name, jstr(bj, "name", ""), fn);
        uint32_t jz = emit(cc, PLC_OP_JZ, 0, in, 0);
        scope_t *s = &cc->scope[v->inner];
        for (int i = 0; i < s->n_vars; i++) {
            var_t *m = &cc->var[s->first_var + i];
            if (m->kind != VK_INPUT) continue;
            const char *txt = jstr(ins, m->name, "");
            if (!*txt) continue;
            val_t x = text_value(cc, txt, m->name);
            ref_t dst = { .type = m->type, .cell = m->cell };
            if (x.type != VT_ERR) ref_store(cc, &dst, x, cc->cur_line, 0);
        }
        user_block(cc, v);
        for (int i = 0; i < s->n_vars; i++) {
            var_t *m = &cc->var[s->first_var + i];
            if (m->kind == VK_OUTPUT) ld_out(cc, outs, m->name, v_of(m->type, m->cell));
        }
        cc->code[jz].d = (uint16_t)cc->n_code;
        emit(cc, PLC_OP_MOV, pr, in, 0);
        return pr;
    }

    static const struct { const char *fn; int op; int q; struct { const char *n; int at, type; } p[4]; struct { const char *n; int at, type; } o[3]; } k[] = {
        { "TON",  PLC_OP_TON,  2, { { "PT", 1, PLC_T_TIME } }, { { "ET", 3, PLC_T_TIME } } },
        { "TOF",  PLC_OP_TOF,  2, { { "PT", 1, PLC_T_TIME } }, { { "ET", 3, PLC_T_TIME } } },
        { "TP",   PLC_OP_TP,   2, { { "PT", 1, PLC_T_TIME } }, { { "ET", 3, PLC_T_TIME } } },
        { "TONR", PLC_OP_TONR, 3, { { "R", 1, PLC_T_BOOL }, { "PT", 2, PLC_T_TIME } }, { { "ET", 4, PLC_T_TIME } } },
        { "CTU",  PLC_OP_CTU,  3, { { "R", 1, PLC_T_BOOL }, { "PV", 2, PLC_T_DINT } }, { { "CV", 4, PLC_T_DINT } } },
        { "CTD",  PLC_OP_CTD,  3, { { "LD", 1, PLC_T_BOOL }, { "PV", 2, PLC_T_DINT } }, { { "CV", 4, PLC_T_DINT } } },
        { "CTUD", PLC_OP_CTUD, 5, { { "CD", 1, PLC_T_BOOL }, { "R", 2, PLC_T_BOOL }, { "LD", 3, PLC_T_BOOL }, { "PV", 4, PLC_T_DINT } },
                                  { { "QD", 6, PLC_T_BOOL }, { "CV", 7, PLC_T_DINT } } },
        { "R_TRIG", PLC_OP_RTRIG, 1, { { NULL, 0, 0 } }, { { NULL, 0, 0 } } },
        { "F_TRIG", PLC_OP_FTRIG, 1, { { NULL, 0, 0 } }, { { NULL, 0, 0 } } },
        { "SR", PLC_OP_SR, 2, { { "R", 1, PLC_T_BOOL } }, { { NULL, 0, 0 } } },
        { "RS", PLC_OP_RS, 2, { { "R1", 1, PLC_T_BOOL } }, { { NULL, 0, 0 } } },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        if (strcasecmp(k[i].fn, fn)) continue;
        if (v->fb != k[i].op) { cc->lx.col = 0; ERR("\"%s\" is not declared as %s", name, fn); return pr; }
        emit(cc, PLC_OP_MOV, v->cell, in, 0);
        for (int p = 0; p < 4 && k[i].p[p].n; p++) {
            const char *txt = jstr(ins, k[i].p[p].n, "");
            int ty = k[i].p[p].type;
            if (!*txt && ty == PLC_T_BOOL) {      /* resets may stay empty */
                emit(cc, PLC_OP_MOV, v->cell + (unsigned)k[i].p[p].at, konst_i(cc, 0), 0);
                continue;
            }
            val_t x = text_value(cc, txt, k[i].p[p].n);
            if (x.type != VT_ERR)
                emit(cc, PLC_OP_MOV, v->cell + (unsigned)k[i].p[p].at, convert(cc, x, ty, cc->cur_line, 0), 0);
        }
        emit(cc, (plc_op_t)v->fb, 0, v->cell, 0);
        for (int o = 0; o < 3 && k[i].o[o].n; o++)
            ld_out(cc, outs, k[i].o[o].n, v_of(k[i].o[o].type, (uint16_t)(v->cell + k[i].o[o].at)));
        emit(cc, PLC_OP_MOV, pr, v->cell + (unsigned)k[i].q, 0);
        return pr;
    }
    cc->lx.col = 0;
    ERR("\"%s\" is not a block", fn);
    return pr;
}

static uint16_t ld_node(cc_t *cc, struct json_object *e, uint16_t in, int *actions)
{
    if (++cc->depth > MAX_DEPTH) { ERR("nested too deeply"); cc->depth--; return in; }
    const char *t = jstr(e, "t", ""), *id = jstr(e, "id", NULL), *v = jstr(e, "v", "");
    const char *keep = cc->cur_elem;
    uint16_t out = in;
    cc->lx.col = 0;

    if (!strcmp(t, "ser")) {
        struct json_object *a = jget(e, "items", json_type_array);
        for (size_t i = 0; a && i < json_object_array_length(a); i++)
            out = ld_node(cc, json_object_array_get_idx(a, i), out, actions);
        cc->depth--;
        return out;
    }
    if (!strcmp(t, "par")) {
        struct json_object *a = jget(e, "branches", json_type_array);
        size_t n = a ? json_object_array_length(a) : 0;
        if (n == 0) { cc->depth--; return in; }
        uint16_t sum = temp_new(cc);
        for (size_t i = 0; i < n; i++) {
            struct json_object *b = json_object_array_get_idx(a, i), *it = jget(b, "items", json_type_array);
            if (it && json_object_array_length(it) == 0) ERR("a branch is empty: it would always pass power");
            uint16_t o = ld_node(cc, b, in, actions);
            if (i == 0) emit(cc, PLC_OP_MOV, sum, o, 0);
            else        emit(cc, PLC_OP_OR, sum, sum, o);
        }
        cc->depth--;
        return sum;
    }
    cc->cur_elem = id;
    uint16_t c;
    if (!strcmp(t, "no") || !strcmp(t, "nc")) {
        bool ok = text_bool(cc, v, "the name of the contact", &c);
        out = probe_new(cc, id);
        if (ok) emit(cc, t[1] == 'o' ? PLC_OP_AND : PLC_OP_ANDN, out, in, c);
    } else if (!strcmp(t, "pos") || !strcmp(t, "neg")) {
        bool ok = text_bool(cc, v, "the name of the contact", &c);
        out = probe_new(cc, id);
        uint16_t st = cells_new(cc, 3);
        if (ok) {
            emit(cc, PLC_OP_MOV, st, c, 0);
            emit(cc, t[0] == 'p' ? PLC_OP_RTRIG : PLC_OP_FTRIG, 0, st, 0);
            emit(cc, PLC_OP_AND, out, in, st + 1U);
        }
    } else if (!strcmp(t, "coil") || !strcmp(t, "ncoil") || !strcmp(t, "set") || !strcmp(t, "rst")) {
        ref_t r;
        (*actions)++;
        out = probe_new(cc, id);
        emit(cc, PLC_OP_MOV, out, in, 0);
        if (text_ref(cc, v, "the name of the coil", &r) && ref_target(cc, &r, cc->cur_line, 0)) {
            if (r.type != PLC_T_BOOL) ERR("a coil needs BOOL, %s is %s", v, vt_name(r.type));
            else if (r.indexed) {
                val_t old = ref_read(cc, &r);
                uint16_t x = temp_new(cc);
                if (t[0] == 'c') emit(cc, PLC_OP_MOV, x, in, 0);
                else if (t[0] == 'n') emit(cc, PLC_OP_NOT, x, in, 0);
                else emit(cc, t[0] == 's' ? PLC_OP_OR : PLC_OP_ANDN, x, old.cell, in);
                ref_store(cc, &r, v_of(PLC_T_BOOL, x), cc->cur_line, 0);
            } else {
                if (t[0] == 'c') emit(cc, PLC_OP_MOV, r.cell, in, 0);
                else if (t[0] == 'n') emit(cc, PLC_OP_NOT, r.cell, in, 0);
                else emit(cc, t[0] == 's' ? PLC_OP_OR : PLC_OP_ANDN, r.cell, r.cell, in);
                bool plain = t[0] == 'c' || t[0] == 'n';
                static const char *const dup = "is driven by two coils; the last one in a scan wins";
                if (plain && r.var) {
                    if (r.var->coil) diag(cc, "warning", cc->cur_line, 0, "%s %s", r.name, dup);
                    r.var->coil = true;
                } else if (plain && r.is_do) {
                    for (uint32_t i = 0; i < cc->n_binds; i++)
                        if (cc->bind[i].kind == PLC_B_DO && cc->bind[i].cell == r.cell) {
                            if (cc->bind[i]._pad) diag(cc, "warning", cc->cur_line, 0, "%s %s", r.name, dup);
                            cc->bind[i]._pad = 1;
                        }
                }
            }
        }
    } else if (!strcmp(t, "box")) {
        int conv[2];
        const fndef_t *f = find_fn(jstr(e, "fn", ""), conv);
        if (!f || (f->fn < F_EQ && f->fn != F_INRANGE)) (*actions)++;
        out = ld_box(cc, e, in, id);
    } else {
        ERR("unknown ladder element \"%s\"", t);
    }
    cc->cur_elem = keep;
    cc->depth--;
    return out;
}

static void ld_rungs(cc_t *cc, struct json_object *prog)
{
    struct json_object *a = jget(prog, "rungs", json_type_array);
    size_t n = a ? json_object_array_length(a) : 0;
    if (n > 500) { ERR("too many rungs (max 500)"); return; }
    for (size_t i = 0; i < n; i++) {
        struct json_object *r = json_object_array_get_idx(a, i);
        cc->cur_line = (int)i + 1;
        cc->n_temp = 0;
        cc->lx.col = 0;
        if (jbool(r, "disabled", false)) continue;
        int actions = 0;
        struct json_object *logic_j = jget(r, "logic", json_type_object);
        struct json_object *items = jget(logic_j, "items", json_type_array);
        if (!items || json_object_array_length(items) == 0) { WARN("the rung is empty"); continue; }
        ld_node(cc, logic_j, konst_i(cc, 1), &actions);
        cc->lx.col = 0;
        if (!actions) WARN("the rung has no coil or block, it does nothing");
    }
}

/* ===== declarations ==================================================== */

static bool ident_ok(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= VNAME || !(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '_') return false;
    return true;
}

static bool reserved(const char *s)
{
    static const char *const k[] = {
        "IF", "THEN", "ELSE", "ELSIF", "END_IF", "CASE", "OF", "END_CASE", "FOR", "TO", "BY", "DO", "END_FOR", "WHILE",
        "END_WHILE", "REPEAT", "UNTIL", "END_REPEAT", "EXIT", "RETURN", "AND", "OR", "XOR", "NOT", "MOD", "TRUE", "FALSE",
        "VAR", "VAR_INPUT", "END_VAR", "PROGRAM", "ARRAY", "PLC", "IO", "SYS", "TON", "TOF", "TP", "TONR", "CTU", "CTD",
        "CTUD", "R_TRIG", "F_TRIG", "SR", "RS",
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
        if (!strcasecmp(k[i], s)) return true;
    int conv[2];
    return type_by_name(s) >= 0 || find_fn(s, conv) != NULL;
}

static int fb_by_name(const char *s)
{
    static const struct { const char *n; int op; } k[] = {
        { "TON", PLC_OP_TON }, { "TOF", PLC_OP_TOF }, { "TP", PLC_OP_TP }, { "TONR", PLC_OP_TONR },
        { "CTU", PLC_OP_CTU }, { "CTD", PLC_OP_CTD }, { "CTUD", PLC_OP_CTUD }, { "R_TRIG", PLC_OP_RTRIG },
        { "F_TRIG", PLC_OP_FTRIG }, { "SR", PLC_OP_SR }, { "RS", PLC_OP_RS },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
        if (!strcasecmp(k[i].n, s)) return k[i].op;
    return 0;
}

/* "INT", "INT[10]", "ARRAY[1..10] OF INT" */
static bool parse_type(cc_t *cc, const char *txt, var_t *v)
{
    char base[64];
    int lo = 0, hi, n = 0, cnt = 0;
    v->type = -1;
    v->fb = 0;
    v->block = v->inner = -1;
    while (*txt == ' ') txt++;
    if (!strncasecmp(txt, "ARRAY", 5) && strchr(txt, '[')) {
        char of[3] = "";
        n = 0;
        if (sscanf(strchr(txt, '['), "[ %d .. %d ] %2[OoFf] %63[A-Za-z0-9_] %n", &lo, &hi, of, base, &n) != 4 ||
            strcasecmp(of, "OF") || strchr(txt, '[')[n])
            return false;
        if (hi < lo || hi - lo >= 4096 || lo < -100000 || hi > 100000) return false;
        cnt = hi - lo + 1;
    } else if (sscanf(txt, " %63[A-Za-z0-9_] [ %d ] %n", base, &cnt, &n) == 2) {
        if (cnt < 1 || cnt > 4096 || n == 0 || txt[n]) return false;
        lo = 0;
    } else if (sscanf(txt, " %63[A-Za-z0-9_] %n", base, &n) == 1 && !txt[n]) {
        cnt = 0;
    } else return false;
    v->count = (uint16_t)cnt;
    v->lo = lo;
    v->type = type_by_name(base);
    if (v->type >= 0) return true;
    if (cnt) return false;
    v->fb = fb_by_name(base);
    if (v->fb) return true;
    for (int i = 0; i < cc->n_blocks; i++)
        if (!strcasecmp(jstr(cc->blocks[i], "name", ""), base)) { v->block = i; return true; }
    return false;
}

static int scope_new(cc_t *cc, const char *name)
{
    if (cc->n_scopes >= (int)MAX_SCOPES) { ERR("too many block instances"); return -1; }
    scope_t *s = &cc->scope[cc->n_scopes];
    memset(s, 0, sizeof(*s));
    snprintf(s->name, sizeof(s->name), "%s", name);
    s->first_var = (int)cc->n_vars;
    return cc->n_scopes++;
}

/* Start value given in the Variables table. */
static void init_value(cc_t *cc, var_t *v, struct json_object *decl)
{
    struct json_object *j = NULL;
    char buf[64];
    if (!json_object_object_get_ex(decl, "init", &j) || !j) {
        if (v->kind == VK_CONST) ERR("constant %s needs a value", v->name);
        return;
    }
    snprintf(buf, sizeof(buf), "%s", json_object_get_string(j));
    if (!buf[0]) { if (v->kind == VK_CONST) ERR("constant %s needs a value", v->name); return; }
    uint32_t n = cc->n_code;
    int e0 = cc->errors;
    text_start(cc, buf);
    val_t x = expr(cc);
    uint16_t c = convert(cc, x, v->type, cc->cur_line, 0);
    if (cc->errors == e0 && (cc->n_code != n || c < C_BASE || c >= T_BASE || cc->lx.t != T_EOF))
        ERR("the start value of %s must be a fixed %s value, not \"%s\"", v->name, plc_type_name((plc_type_t)v->type), buf);
    cc->n_code = n;
    if (cc->errors != e0) return;
    unsigned cnt = v->count ? v->count : 1;
    for (unsigned i = 0; i < cnt; i++) cc->init[v->cell + i] = cc->konst[c - C_BASE];
}

static void declare(cc_t *cc, int scope, struct json_object *vars, bool block, int block_idx)
{
    size_t n = vars ? json_object_array_length(vars) : 0;
    scope_t *s = &cc->scope[scope];
    s->first_var = (int)cc->n_vars;
    /* this scope's variables stay together: inner scopes are made afterwards */
    for (size_t i = 0; i < n; i++) {
        struct json_object *d = json_object_array_get_idx(vars, i);
        const char *name = jstr(d, "name", ""), *type = jstr(d, "type", ""), *kind = jstr(d, "kind", "local");
        if (!ident_ok(name)) { ERR("\"%.40s\" is not a valid name (letters, digits and _, max %d)", name, VNAME - 1); continue; }
        if (reserved(name)) { ERR("\"%s\" is a reserved word", name); continue; }
        if (find_in(cc, scope, name)) { ERR("\"%s\" is declared twice", name); continue; }
        if (cc->n_vars >= MAX_VARS) { ERR("too many variables"); return; }
        var_t v = { .scope = scope, .writer_prog = -1 };
        snprintf(v.name, sizeof(v.name), "%s", name);
        if (!parse_type(cc, type, &v)) { ERR("%s: \"%.40s\" is not a type", name, type); continue; }
        v.kind = !strcmp(kind, "const") ? VK_CONST : !strcmp(kind, "input") ? VK_INPUT : !strcmp(kind, "output") ? VK_OUTPUT : VK_LOCAL;
        if ((v.kind == VK_INPUT || v.kind == VK_OUTPUT) && (!block || v.count || v.type < 0)) {
            ERR("%s: only single values in a block can be inputs or outputs", name);
            continue;
        }
        if (scope == 0) {
            v.kind = !strcmp(kind, "const") ? VK_CONST : VK_GLOBAL;
            static const char *const st[] = { "state", "running", "scan_us", "scan_max_us", "late_max_us", "missed", "math_errors" };
            for (size_t k = 0; k < sizeof(st) / sizeof(st[0]); k++)
                if (!strcasecmp(st[k], name)) ERR("plc.%s is used by the system, choose another name", name);
        }
        v.retain = jbool(d, "retain", false);
        if (v.kind == VK_CONST && (v.type < 0 || v.count)) { ERR("constant %s must be a single value", name); continue; }
        if (v.type >= 0) v.cell = cells_new(cc, v.count ? v.count : 1);
        else if (v.fb)   v.cell = cells_new(cc, plc_fb_cells((plc_op_t)v.fb));
        if (v.type >= 0) init_value(cc, &v, d);
        cc->var[cc->n_vars++] = v;
        s->n_vars++;
    }
    /* instances of own blocks */
    int first = s->first_var, cnt = s->n_vars;
    for (int i = 0; i < cnt; i++) {
        var_t *v = &cc->var[first + i];
        if (v->block < 0) continue;
        if (v->block == block_idx || ++cc->fb_depth > MAX_FB_DEPTH) {
            ERR("block %s contains itself", jstr(cc->blocks[v->block], "name", "?"));
            v->block = -1;
            v->type = PLC_T_BOOL;
            v->cell = 0;
            continue;
        }
        char nm[PLC_ID_LEN + VNAME + 2];
        snprintf(nm, sizeof(nm), "%s.%s", s->name, v->name);
        nm[PLC_ID_LEN - 1] = '\0';
        int in = scope_new(cc, nm);
        if (in < 0) return;
        cc->var[first + i].inner = in;
        declare(cc, in, jget(cc->blocks[cc->var[first + i].block], "vars", json_type_array), true, cc->var[first + i].block);
        cc->fb_depth--;
        s = &cc->scope[scope];
    }
}

/* Own blocks are copied in at every call: no call stack, fixed scan time. */
static void user_block(cc_t *cc, var_t *inst)
{
    int scope = cc->scope_cur, ret = cc->ret_chain, loops = cc->n_loop, line = cc->cur_line;
    uint32_t n_temp = cc->n_temp;
    const char *where = cc->where, *elem = cc->cur_elem;
    bool in_block = cc->in_block;
    struct json_object *probe = cc->probe_prog;
    lex_t lx = cc->lx;
    struct json_object *b = cc->blocks[inst->block];
    int in = inst->inner;

    if (++cc->fb_depth > MAX_FB_DEPTH) { ERR("blocks are nested too deeply"); cc->fb_depth--; return; }
    cc->scope_cur = in;
    cc->where = jstr(b, "name", "");
    cc->cur_elem = NULL;
    cc->in_block = true;
    cc->ret_chain = -1;
    cc->n_loop = 0;
    cc->probe_prog = NULL;
    bool st = cc->st;
    cc->st = strcmp(jstr(b, "lang", "ST"), "LD") != 0;
    if (!cc->st) ld_rungs(cc, b);
    else {
        lex_init(&cc->lx, jstr(b, "source", ""));
        lex_next(cc);
        statements(cc, NULL);
    }
    chain_fix(cc, cc->ret_chain, cc->n_code);
    cc->fb_depth--;
    cc->st = st;
    cc->scope_cur = scope;
    cc->ret_chain = ret;
    cc->n_loop = loops;
    cc->where = where;
    cc->cur_elem = elem;
    cc->in_block = in_block;
    cc->probe_prog = probe;
    cc->lx = lx;
    cc->cur_line = line;
    cc->n_temp = n_temp;
}

/* ===== the whole project =============================================== */

static int tag_type(const char *t, double scale, double offset)
{
    static const struct { const char *n; int t; } k[] = {
        { "bool", PLC_T_BOOL }, { "i16", PLC_T_INT }, { "u16", PLC_T_UINT }, { "i32", PLC_T_DINT }, { "u32", PLC_T_UDINT },
        { "i64", PLC_T_LINT }, { "u64", PLC_T_LINT }, { "f32", PLC_T_REAL }, { "f64", PLC_T_LREAL },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
        if (!strcmp(k[i].n, t))
            return k[i].t != PLC_T_BOOL && (scale != 1.0 || offset != 0.0) ? PLC_T_LREAL : k[i].t;
    return -1;
}

static void load_tags(cc_t *cc, struct json_object *tags)
{
    size_t n = tags && json_object_is_type(tags, json_type_array) ? json_object_array_length(tags) : 0;
    cc->tag = calloc(n ? n : 1, sizeof(tag_t));
    for (size_t i = 0; cc->tag && i < n; i++) {
        struct json_object *j = json_object_array_get_idx(tags, i);
        const char *src = jstr(j, "source", "");
        /* io.* are bindings and the project's own plc.* tags are its variables */
        if (!strcmp(src, "io") || !strcmp(src, "plc")) continue;
        tag_t *t = &cc->tag[cc->n_tags++];
        snprintf(t->id, sizeof(t->id), "%s", jstr(j, "id", ""));
        t->type = jint(j, "count", 1) == 1 ? tag_type(jstr(j, "type", ""), jnum(j, "scale", 1), jnum(j, "offset", 0)) : -1;
        t->address = (uint32_t)jint(j, "address", 0);
        t->words = (uint32_t)jint(j, "words", 1);
    }
}

static void input_policies(cc_t *cc)
{
    struct json_object *in = jget(cc->project, "inputs", json_type_object);
    for (uint32_t i = 0; i < cc->n_binds; i++) {
        plc_bind_t *b = &cc->bind[i];
        b->_pad = 0;
        if (b->kind != PLC_B_TAG_IN) continue;
        struct json_object *p = jget(in, b->id, json_type_object);
        if (p && !strcmp(jstr(p, "policy", "hold"), "substitute")) {
            b->substitute = 1;
            b->subst = jnum(p, "value", 0);
            if (!isfinite(b->subst)) b->subst = 0;
        }
        if (cc->writes_do && !cc->bind_ok_used[i]) {
            cc->where = "";
            diag(cc, "warning", 0, 0, "outputs are driven, but %s.OK is never checked: if the value goes bad, the last one is used%s",
                 b->id, b->substitute ? " (or the substitute)" : "");
        }
    }
}

static uint16_t place(const cc_t *cc, uint16_t c)
{
    if (c >= T_BASE) return (uint16_t)(cc->n_cells + cc->n_konst + (c - T_BASE));
    if (c >= C_BASE) return (uint16_t)(cc->n_cells + (c - C_BASE));
    return c;
}

static void relocate(cc_t *cc)
{
    for (uint32_t i = 0; i < cc->n_code; i++) {
        plc_instr_t *q = &cc->code[i];
        for (const char *o = plc_op_operands((plc_op_t)q->op); o && *o; o++) {
            if (*o == 'd' || (*o == 'x' && q->op == PLC_OP_STX)) q->d = place(cc, q->d);
            if (*o == 'a' || *o == 'f' || (*o == 'x' && q->op == PLC_OP_LDX)) q->a = place(cc, q->a);
            if (*o == 'b') q->b = place(cc, q->b);
        }
    }
}

static void add_symbol(struct json_object *arr, plc_sym_t *sym, uint32_t *n, const char *scope, const var_t *v, bool hidden)
{
    char name[PLC_ID_LEN + VNAME + 2];
    snprintf(name, sizeof(name), "%s.%s", scope, v->name);
    if (strlen(name) >= PLC_ID_LEN || *n >= PLC_MAX_SYMS) return;
    plc_sym_t *s = &sym[(*n)++];
    memset(s, 0, sizeof(*s));
    snprintf(s->name, sizeof(s->name), "%.63s", name);
    s->cell = v->cell;
    s->count = v->fb ? (uint16_t)plc_fb_cells((plc_op_t)v->fb) : v->count ? v->count : 1;
    s->type = v->fb ? (uint8_t)(PLC_T_COUNT + v->fb) : (uint8_t)v->type;
    s->retain = v->retain;
    if (hidden) return;
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "name", json_object_new_string(name));
    json_object_object_add(o, "cell", json_object_new_int(v->cell));
    json_object_object_add(o, "count", json_object_new_int(v->count));
    if (v->count) json_object_object_add(o, "lo", json_object_new_int(v->lo));
    static const struct { int op; const char *n; const char *m; } fb[] = {
        { PLC_OP_TON, "TON", "IN:BOOL PT:TIME Q:BOOL ET:TIME" }, { PLC_OP_TOF, "TOF", "IN:BOOL PT:TIME Q:BOOL ET:TIME" },
        { PLC_OP_TP, "TP", "IN:BOOL PT:TIME Q:BOOL ET:TIME" }, { PLC_OP_TONR, "TONR", "IN:BOOL R:BOOL PT:TIME Q:BOOL ET:TIME" },
        { PLC_OP_CTU, "CTU", "CU:BOOL R:BOOL PV:DINT Q:BOOL CV:DINT" }, { PLC_OP_CTD, "CTD", "CD:BOOL LD:BOOL PV:DINT Q:BOOL CV:DINT" },
        { PLC_OP_CTUD, "CTUD", "CU:BOOL CD:BOOL R:BOOL LD:BOOL PV:DINT QU:BOOL QD:BOOL CV:DINT" },
        { PLC_OP_RTRIG, "R_TRIG", "CLK:BOOL Q:BOOL" }, { PLC_OP_FTRIG, "F_TRIG", "CLK:BOOL Q:BOOL" },
        { PLC_OP_SR, "SR", "S1:BOOL R:BOOL Q1:BOOL" }, { PLC_OP_RS, "RS", "S:BOOL R1:BOOL Q1:BOOL" },
    };
    if (v->fb) {
        for (size_t i = 0; i < sizeof(fb) / sizeof(fb[0]); i++)
            if (fb[i].op == v->fb) {
                json_object_object_add(o, "type", json_object_new_string(fb[i].n));
                json_object_object_add(o, "members", json_object_new_string(fb[i].m));
            }
    } else json_object_object_add(o, "type", json_object_new_string(plc_type_name((plc_type_t)v->type)));
    static const char *const kn[] = { "local", "const", "input", "output", "inout", "global" };
    json_object_object_add(o, "kind", json_object_new_string(kn[v->kind]));
    json_object_array_add(arr, o);
}

plc_result_t plc_compile(struct json_object *project, struct json_object *tags)
{
    plc_result_t res = { .report = json_object_new_object() };
    cc_t *cc = calloc(1, sizeof(*cc));
    plc_sym_t *sym = calloc(PLC_MAX_SYMS, sizeof(*sym));
    struct json_object *rep = res.report, *syms = json_object_new_array(), *ptags = json_object_new_array();
    cc->diags = json_object_new_array();
    cc->probes = json_object_new_object();
    cc->project = project;
    cc->cur_prog = -1;
    cc->ret_chain = -1;
    cc->mult = 1;
    cc->plc_addr = PLC_TAG_BASE;
    uint32_t n_sym = 0;
    int cycle_ms = jint(project, "cycleMs", 10);

    load_tags(cc, tags);
    cc->where = "";
    if (!json_object_is_type(project, json_type_object)) ERR("the project is not valid or nested too deeply");
    if (cycle_ms < 5 || cycle_ms > 1000) { ERR("the cycle time must be 5 to 1000 ms"); cycle_ms = 10; }

    struct json_object *blocks = jget(project, "blocks", json_type_array), *progs = jget(project, "programs", json_type_array);
    for (size_t i = 0; blocks && i < json_object_array_length(blocks); i++) {
        struct json_object *b = json_object_array_get_idx(blocks, i);
        const char *bn = jstr(b, "name", "");
        if (cc->n_blocks >= MAX_BLOCKS) { ERR("too many blocks (max %d)", MAX_BLOCKS); break; }
        if (!ident_ok(bn) || reserved(bn)) { ERR("\"%.40s\" is not a valid block name", bn); continue; }
        for (int k = 0; k < cc->n_blocks; k++)
            if (!strcasecmp(jstr(cc->blocks[k], "name", ""), bn)) ERR("there are two blocks named %s", bn);
        cc->blocks[cc->n_blocks++] = b;
    }

    /* project variables: PLC tags */
    int g = scope_new(cc, "plc");
    declare(cc, g, jget(project, "globals", json_type_array), false, -1);
    for (int i = 0; i < cc->scope[0].n_vars; i++) {
        var_t *v = &cc->var[cc->scope[0].first_var + i];
        if (v->kind != VK_GLOBAL || v->type < 0 || v->count || v->type == PLC_T_TIME) {
            if (v->kind == VK_GLOBAL && v->inner < 0 && !v->fb) add_symbol(syms, sym, &n_sym, "plc", v, false);
            continue;
        }
        char id[PLC_ID_LEN] = "plc.";
        for (size_t k = 0; v->name[k]; k++) { id[4 + k] = (char)tolower((unsigned char)v->name[k]); id[5 + k] = '\0'; }
        int words = type_words(v->type);
        if (cc->plc_addr + 4 > PLC_TAG_LAST) { ERR("too many PLC tags"); break; }
        if (cc->n_binds < PLC_MAX_BINDS) {
            plc_bind_t *b = &cc->bind[cc->n_binds++];
            memset(b, 0, sizeof(*b));
            b->kind = PLC_B_TAG_OUT;
            b->type = (uint8_t)v->type;
            b->cell = v->cell;
            b->ok_cell = PLC_NO_CELL;
            b->addr = cc->plc_addr;
            snprintf(b->id, sizeof(b->id), "%s", id);
        } else { ERR("too many tags and registers used (max %u)", PLC_MAX_BINDS); break; }
        static const char *const tn[] = { "bool", "i16", "u16", "i32", "u32", "i64", "f32", "f64" };
        struct json_object *t = json_object_new_object(), *d = json_object_array_get_idx(jget(project, "globals", json_type_array), 0);
        for (size_t k = 0; k < json_object_array_length(jget(project, "globals", json_type_array)); k++) {
            d = json_object_array_get_idx(jget(project, "globals", json_type_array), k);
            if (!strcasecmp(jstr(d, "name", ""), v->name)) break;
        }
        json_object_object_add(t, "id", json_object_new_string(id));
        json_object_object_add(t, "type", json_object_new_string(tn[v->type]));
        json_object_object_add(t, "address", json_object_new_int((int)cc->plc_addr));
        json_object_object_add(t, "words", json_object_new_int(words));
        json_object_object_add(t, "label", json_object_new_string(v->name));
        json_object_object_add(t, "unit", json_object_new_string(jstr(d, "unit", "")));
        json_object_object_add(t, "description", json_object_new_string(jstr(d, "comment", "")));
        json_object_array_add(ptags, t);
        cc->plc_addr += 4;
        add_symbol(syms, sym, &n_sym, "plc", v, false);
    }

    /* programs */
    size_t np = progs ? json_object_array_length(progs) : 0;
    if (np > PLC_MAX_PROGS) { ERR("too many programs (max %u)", PLC_MAX_PROGS); np = PLC_MAX_PROGS; }
    for (size_t i = 0; i < np; i++) {
        struct json_object *p = json_object_array_get_idx(progs, i);
        const char *name = jstr(p, "name", ""), *lang = jstr(p, "lang", "");
        bool ld = !strcmp(lang, "LD");
        size_t nl = strlen(name);
        cc->where = name;
        cc->cur_line = 0;
        cc->lx.col = 0;
        if (!ident_ok(name) || reserved(name)) { ERR("\"%.40s\" is not a valid program name", name); continue; }
        if (!ld && strcmp(lang, "ST")) { ERR("unknown language \"%.10s\"", lang); continue; }
        if (nl < 4 || strcmp(name + nl - 3, ld ? "_LD" : "_ST")) ERR("the name of this program must end with %s", ld ? "_LD" : "_ST");
        for (size_t k = 0; k < i; k++)
            if (!strcasecmp(jstr(json_object_array_get_idx(progs, k), "name", ""), name)) ERR("there are two programs named %s", name);
        if (!jbool(p, "enabled", true)) continue;
        int every = jint(p, "every", 1);
        if (every < 1 || every > 1000) { ERR("\"every\" must be 1 to 1000 cycles"); every = 1; }

        int sc = scope_new(cc, name);
        if (sc < 0) break;
        declare(cc, sc, jget(p, "vars", json_type_array), false, -1);
        cc->scope_cur = sc;
        cc->cur_prog = (int)cc->n_progs;
        plc_prog_t *pr = &cc->prog[cc->n_progs++];
        snprintf(pr->name, sizeof(pr->name), "%s", name);
        pr->start = cc->n_code;
        pr->every = (uint16_t)every;
        pr->phase = (uint16_t)((cc->n_progs - 1) % (uint32_t)every);    /* spread slow programs */
        cc->ret_chain = -1;
        cc->n_loop = 0;
        cc->depth = 0;
        cc->n_temp = 0;
        cc->probe_prog = json_object_new_object();
        cc->st = !ld;
        if (ld) ld_rungs(cc, p);
        else {
            lex_init(&cc->lx, jstr(p, "source", ""));
            lex_next(cc);
            statements(cc, NULL);
        }
        cc->st = false;
        chain_fix(cc, cc->ret_chain, cc->n_code);
        emit(cc, PLC_OP_END, 0, 0, 0);
        json_object_object_add(cc->probes, name, cc->probe_prog);
        cc->probe_prog = NULL;
        cc->cur_prog = -1;

        cc->cur_line = 0;
        cc->lx.col = 0;
        for (int s = sc; s < cc->n_scopes; s++)
            for (int k = 0; k < cc->scope[s].n_vars; k++) {
                var_t *v = &cc->var[cc->scope[s].first_var + k];
                if (s == sc && !v->read && !v->written && v->kind != VK_CONST) WARN("%s is never used", v->name);
                if (v->inner < 0 && (v->type >= 0 || v->fb)) add_symbol(syms, sym, &n_sym, cc->scope[s].name, v, s != sc);
            }
    }
    cc->where = "";
    cc->cur_line = 0;
    cc->lx.col = 0;
    if (cc->n_progs == 0) {
        WARN("there is no program yet");
        emit(cc, PLC_OP_END, 0, 0, 0);
    }
    input_policies(cc);

    double us = PLC_US_BASE + cc->cost * PLC_US_PER_INSTR;
    if (us > cycle_ms * 1000.0 * 0.5)
        ERR("the programs need about %.1f ms per scan, more than half of the %d ms cycle", us / 1000.0, cycle_ms);
    if (cc->open_loop) WARN("loops with a variable number of turns: the scan time depends on them");
    relocate(cc);

    uint32_t total = cc->n_cells + cc->n_konst + cc->max_temp;
    if (total == 0) total = 1;
    if (!cc->errors) {
        memcpy(&cc->init[cc->n_cells], cc->konst, cc->n_konst * sizeof(plc_cell_t));
        plc_image_t im = { .hdr = { .cycle_us = (uint32_t)cycle_ms * 1000U, .n_instr = cc->n_code, .n_cells = total,
                                    .n_progs = cc->n_progs, .n_binds = cc->n_binds, .n_syms = n_sym },
                           .code = cc->code, .lines = cc->lines, .init = cc->init, .progs = cc->prog, .binds = cc->bind, .syms = sym };
        struct json_object *safe = jget(jget(project, "outputs", json_type_object), "hold", json_type_array);
        for (size_t i = 0; safe && i < PLC_DO_COUNT && i < json_object_array_length(safe); i++)
            im.hdr.safe_hold[i] = json_object_get_boolean(json_object_array_get_idx(safe, i)) ? 1 : 0;
        res.image = plc_image_build(&im, &res.image_len);
        char err[128] = "out of memory";
        plc_image_t chk;
        if (!res.image || plc_image_load(res.image, res.image_len, &chk, err, sizeof(err)) != 0) {
            ERR("internal error: %s", err);
            free(res.image);
            res.image = NULL;
        } else plc_image_free(&chk);
    }

    json_object_object_add(rep, "ok", json_object_new_boolean(cc->errors == 0));
    json_object_object_add(rep, "diags", cc->diags);
    struct json_object *st = json_object_new_object();
    json_object_object_add(st, "instructions", json_object_new_int((int)cc->n_code));
    json_object_object_add(st, "maxInstructions", json_object_new_int(PLC_MAX_INSTR));
    json_object_object_add(st, "cells", json_object_new_int((int)total));
    json_object_object_add(st, "maxCells", json_object_new_int(PLC_MAX_CELLS));
    json_object_object_add(st, "estimateUs", json_object_new_int((int)us));
    json_object_object_add(st, "openLoops", json_object_new_boolean(cc->open_loop));
    json_object_object_add(st, "cycleMs", json_object_new_int(cycle_ms));
    json_object_object_add(rep, "stats", st);
    json_object_object_add(rep, "symbols", syms);
    json_object_object_add(rep, "probes", cc->probes);
    json_object_object_add(rep, "plcTags", ptags);
    struct json_object *ba = json_object_new_array();
    static const char *const bk[] = { "di", "do", "tag", "plc", "regIn", "regOut" };
    for (uint32_t i = 0; i < cc->n_binds; i++) {
        struct json_object *b = json_object_new_object();
        json_object_object_add(b, "kind", json_object_new_string(bk[cc->bind[i].kind]));
        json_object_object_add(b, "type", json_object_new_string(plc_type_name((plc_type_t)cc->bind[i].type)));
        json_object_object_add(b, "id", json_object_new_string(cc->bind[i].id));
        json_object_object_add(b, "addr", json_object_new_int((int)cc->bind[i].addr));
        json_object_object_add(b, "cell", json_object_new_int(cc->bind[i].cell));
        json_object_object_add(b, "words", json_object_new_int(type_words(cc->bind[i].type)));
        if (cc->bind[i].ok_cell != PLC_NO_CELL) json_object_object_add(b, "okCell", json_object_new_int(cc->bind[i].ok_cell));
        json_object_array_add(ba, b);
    }
    json_object_object_add(rep, "binds", ba);
    if (res.image) {
        uint32_t crc;
        memcpy(&crc, (uint8_t *)res.image + 8, 4);
        char h[12];
        snprintf(h, sizeof(h), "%08x", crc);
        json_object_object_add(rep, "hash", json_object_new_string(h));
    }
    free(sym);
    free(cc->tag);
    free(cc);
    return res;
}

void plc_result_free(plc_result_t *r)
{
    if (r->report) json_object_put(r->report);
    free(r->image);
    memset(r, 0, sizeof(*r));
}
