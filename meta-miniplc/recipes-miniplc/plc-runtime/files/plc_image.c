#include "plc_image.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(plc_instr_t) == 8, "file layout");
_Static_assert(sizeof(plc_cell_t) == 8, "file layout");
_Static_assert(sizeof(plc_bind_t) == 88, "file layout");
_Static_assert(sizeof(plc_prog_t) == 40, "file layout");
_Static_assert(sizeof(plc_sym_t) == 72, "file layout");
_Static_assert(sizeof(plc_img_hdr_t) == 48, "file layout");

const char *plc_type_name(plc_type_t t)
{
    static const char *const k[] = { "BOOL", "INT", "UINT", "DINT", "UDINT", "LINT", "REAL", "LREAL", "TIME" };
    return (unsigned)t < PLC_T_COUNT ? k[t] : "?";
}

uint32_t plc_crc32(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t crc = 0xFFFFFFFFu;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = crc & 1u ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return ~crc;
}

/* Parts in file order. The sizes are multiples of 4; doubles come first so that
 * they are aligned in the loaded block. */
enum { P_INIT, P_BIND, P_CODE, P_PROG, P_SYM, P_LINE, P_COUNT };

static void parts(const plc_img_hdr_t *h, size_t size[P_COUNT])
{
    size[P_INIT] = h->n_cells * sizeof(plc_cell_t);
    size[P_BIND] = h->n_binds * sizeof(plc_bind_t);
    size[P_CODE] = h->n_instr * sizeof(plc_instr_t);
    size[P_PROG] = h->n_progs * sizeof(plc_prog_t);
    size[P_SYM]  = h->n_syms * sizeof(plc_sym_t);
    size[P_LINE] = h->n_instr * sizeof(plc_line_t);
}

void *plc_image_build(const plc_image_t *im, size_t *len)
{
    size_t sz[P_COUNT], total = sizeof(plc_img_hdr_t);
    parts(&im->hdr, sz);
    for (int i = 0; i < P_COUNT; i++) total += sz[i];
    uint8_t *buf = calloc(1, total), *p = buf + sizeof(plc_img_hdr_t);
    if (!buf) return NULL;
    const void *src[P_COUNT] = { im->init, im->binds, im->code, im->progs, im->syms, im->lines };
    for (int i = 0; i < P_COUNT; i++) {
        if (sz[i]) memcpy(p, src[i], sz[i]);
        p += sz[i];
    }
    plc_img_hdr_t h = im->hdr;
    h.magic = PLC_IMG_MAGIC;
    h.version = PLC_IMG_VERSION;
    h.size = (uint32_t)total;
    memcpy(buf, &h, sizeof(h));
    h.crc = plc_crc32(buf + 12, total - 12);
    memcpy(buf, &h, sizeof(h));
    *len = total;
    return buf;
}

static bool name_ok(const char *s, size_t size)
{
    return memchr(s, 0, size) != NULL && s[0];
}

static const char *verify(const plc_image_t *im)
{
    const plc_img_hdr_t *h = &im->hdr;
    uint32_t nc = h->n_cells;

    for (uint32_t i = 0; i < h->n_instr; i++) {
        const plc_instr_t *q = &im->code[i];
        const char *o = plc_op_operands((plc_op_t)q->op);
        if (!o) return "unknown instruction";
        unsigned ext = 0;
        if (strchr(o, 'x')) {                     /* array access: EXT with the size follows */
            if (i + 1 >= h->n_instr || im->code[i + 1].op != PLC_OP_EXT) return "bad array access";
            ext = im->code[i + 1].d;
            uint32_t base = q->op == PLC_OP_LDX ? q->a : q->d;
            if (ext == 0 || base + ext > nc) return "bad array access";
        }
        for (const char *s = o; *s; s++) {
            if ((*s == 'd' && q->d >= nc) || (*s == 'a' && q->a >= nc) || (*s == 'b' && q->b >= nc))
                return "cell out of range";
            if (*s == 'j' && (q->d >= h->n_instr || im->code[q->d].op == PLC_OP_EXT)) return "bad jump";
            if (*s == 'f' && q->a + plc_fb_cells((plc_op_t)q->op) > nc) return "bad block";
        }
    }
    if (h->n_instr == 0 || im->code[h->n_instr - 1].op != PLC_OP_END) return "does not end";
    for (uint32_t i = 0; i < h->n_progs; i++) {
        const plc_prog_t *p = &im->progs[i];
        if (!name_ok(p->name, sizeof(p->name)) || p->start >= h->n_instr || p->every == 0 ||
            p->phase >= p->every || im->code[p->start].op == PLC_OP_EXT)
            return "bad program";
    }
    for (uint32_t i = 0; i < h->n_binds; i++) {
        const plc_bind_t *b = &im->binds[i];
        if (b->kind >= PLC_B_KINDS || b->type >= PLC_T_COUNT || b->cell >= nc ||
            (b->ok_cell != PLC_NO_CELL && b->ok_cell >= nc) || !isfinite(b->subst) ||
            !memchr(b->id, 0, sizeof(b->id)))
            return "bad binding";
        bool dio = b->kind == PLC_B_DI || b->kind == PLC_B_DO;
        bool reg = b->kind == PLC_B_REG_IN || b->kind == PLC_B_REG_OUT;
        if ((dio && (b->addr >= PLC_DO_COUNT || b->type != PLC_T_BOOL)) || (reg && b->addr > 49996U))
            return "bad binding address";
    }
    for (uint32_t i = 0; i < h->n_syms; i++) {
        const plc_sym_t *s = &im->syms[i];
        if (!name_ok(s->name, sizeof(s->name)) || s->count == 0 || (uint32_t)s->cell + s->count > nc)
            return "bad symbol";
    }
    for (uint32_t i = 0; i < h->n_instr; i++)
        if (im->lines[i].prog >= h->n_progs && h->n_progs) return "bad line table";
    return NULL;
}

int plc_image_load(const void *data, size_t len, plc_image_t *im, char *err, size_t en)
{
    memset(im, 0, sizeof(*im));
    plc_img_hdr_t h;
    const char *bad = NULL;
    if (len < sizeof(h)) { snprintf(err, en, "program file is too short"); return -1; }
    memcpy(&h, data, sizeof(h));
    size_t sz[P_COUNT], total = sizeof(h);
    if (h.magic != PLC_IMG_MAGIC) bad = "not a PLC program";
    else if (h.version != PLC_IMG_VERSION) bad = "made for another firmware version";
    else if (h.n_instr > PLC_MAX_INSTR || h.n_cells > PLC_MAX_CELLS || h.n_progs > PLC_MAX_PROGS ||
             h.n_binds > PLC_MAX_BINDS || h.n_syms > PLC_MAX_SYMS || h.cycle_us < 5000 || h.cycle_us > 1000000)
        bad = "size limits exceeded";
    else {
        parts(&h, sz);
        for (int i = 0; i < P_COUNT; i++) total += sz[i];
        if (total != len || h.size != len) bad = "wrong size";
        else if (plc_crc32((const uint8_t *)data + 12, len - 12) != h.crc) bad = "damaged (checksum)";
    }
    if (bad) { snprintf(err, en, "program file: %s", bad); return -1; }

    uint8_t *blk = malloc(total - sizeof(h) + 8);
    if (!blk) { snprintf(err, en, "out of memory"); return -1; }
    memcpy(blk, (const uint8_t *)data + sizeof(h), total - sizeof(h));
    im->hdr = h;
    im->block = blk;
    im->init  = (const void *)blk; blk += sz[P_INIT];
    im->binds = (const void *)blk; blk += sz[P_BIND];
    im->code  = (const void *)blk; blk += sz[P_CODE];
    im->progs = (const void *)blk; blk += sz[P_PROG];
    im->syms  = (const void *)blk; blk += sz[P_SYM];
    im->lines = (const void *)blk;
    if ((bad = verify(im)) != NULL) {
        snprintf(err, en, "program file: %s", bad);
        plc_image_free(im);
        return -1;
    }
    return 0;
}

int plc_image_load_file(const char *path, plc_image_t *im, char *err, size_t en)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, en, "no program"); return -1; }
    int rc = -1;
    uint8_t *buf = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        long n = ftell(f);
        if (n > 0 && n < 2 * 1024 * 1024 && (buf = malloc((size_t)n)) != NULL) {
            rewind(f);
            if (fread(buf, 1, (size_t)n, f) == (size_t)n) rc = plc_image_load(buf, (size_t)n, im, err, en);
            else snprintf(err, en, "cannot read the program file");
        } else snprintf(err, en, "program file has a wrong size");
    }
    free(buf);
    fclose(f);
    return rc;
}

void plc_image_free(plc_image_t *im)
{
    free(im->block);
    memset(im, 0, sizeof(*im));
}
