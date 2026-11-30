#include "plc_exec.h"

#include <stdlib.h>
#include <string.h>

int plc_exec_init(plc_exec_t *x, plc_image_t *img)
{
    memset(x, 0, sizeof(*x));
    x->cell = malloc(img->hdr.n_cells * sizeof(plc_cell_t));
    if (!x->cell) { plc_image_free(img); return -1; }
    x->img = *img;
    memset(img, 0, sizeof(*img));
    memcpy(x->cell, x->img.init, x->img.hdr.n_cells * sizeof(plc_cell_t));
    return 0;
}

void plc_exec_free(plc_exec_t *x)
{
    free(x->cell);
    plc_image_free(&x->img);
    memset(x, 0, sizeof(*x));
}

void plc_exec_restart(plc_exec_t *x)
{
    const plc_img_hdr_t *h = &x->img.hdr;
    uint32_t next = 0;
    /* Symbols are in cell order within a scope but not overall: keep the retained
     * ones aside in place by copying around them. */
    for (uint32_t c = 0; c < h->n_cells; c = next) {
        uint32_t stop = h->n_cells, skip = 0;
        for (uint32_t i = 0; i < h->n_syms; i++) {
            const plc_sym_t *s = &x->img.syms[i];
            if (s->retain && s->cell >= c && s->cell < stop) { stop = s->cell; skip = s->count; }
        }
        memcpy(x->cell + c, x->img.init + c, (stop - c) * sizeof(plc_cell_t));
        next = stop + skip;
        if (stop == h->n_cells) break;
    }
    x->scans = 0;
    x->math_errors = 0;
}

plc_fault_t plc_exec_scan(plc_exec_t *x, int64_t now_ms)
{
    plc_vm_t vm = { .cell = x->cell, .now_ms = now_ms, .budget = PLC_LOOP_BUDGET };
    plc_fault_t f = PLC_FAULT_NONE;
    for (uint32_t i = 0; i < x->img.hdr.n_progs && f == PLC_FAULT_NONE; i++) {
        const plc_prog_t *p = &x->img.progs[i];
        if (p->every == 1 || x->scans % p->every == p->phase)
            f = plc_vm_run(&vm, x->img.code, p->start);
    }
    x->scans++;
    x->math_errors += vm.math_errors;
    x->fault_pc = vm.fault_pc;
    return f;
}

void plc_exec_input(plc_exec_t *x, const plc_bind_t *b, plc_cell_t v, bool good)
{
    if (good) x->cell[b->cell] = v;
    else if (b->substitute) {
        if (plc_type_is_float((plc_type_t)b->type)) x->cell[b->cell].f = b->subst;
        else x->cell[b->cell].i = (int64_t)b->subst;
    }
    if (b->ok_cell != PLC_NO_CELL) x->cell[b->ok_cell].i = good;
}

plc_move_t *plc_exec_moves(const plc_image_t *from, const plc_image_t *to, uint32_t *n)
{
    *n = 0;
    plc_move_t *m = malloc((to->hdr.n_syms + 1) * sizeof(*m));
    if (!m) return NULL;
    for (uint32_t i = 0; i < to->hdr.n_syms; i++)
        for (uint32_t k = 0; k < from->hdr.n_syms; k++) {
            const plc_sym_t *a = &from->syms[k], *b = &to->syms[i];
            if (a->type == b->type && a->count == b->count && !strcmp(a->name, b->name)) {
                m[(*n)++] = (plc_move_t){ a->cell, b->cell, a->count };
                break;
            }
        }
    return m;
}

void plc_exec_apply_moves(const plc_cell_t *from, plc_cell_t *to, const plc_move_t *m, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t k = 0; k < m[i].count; k++) to[m[i].to + k] = from[m[i].from + k];
}
