/**
 * @file screens_view.c
 * See screens_view.h. Only the page on screen has LVGL objects; moving to another
 * page deletes them and builds the next. Trends keep their history in memory
 * (10 minutes, one sample a second) for every tag a trend uses, on any page.
 */
#define _GNU_SOURCE
#include "screens_view.h"
#include "plc_ctl.h"
#include "screens_config.h"

#include <lvgl/lvgl_private.h>          /* lv_image_cache_drop() */
#include <mdcu_pool.h>
#include <mdcu_tag.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define BAR_H      (SV_PAGE_H - SCR_CANVAS_H)      /* page bar: 40 */
#define SAMPLES    (SCR_TREND_MINUTES * 60)
#define TREND_FULL 1000                            /* chart units for min .. max */
#define RUNNING_TAG "plc.running"

static const uint32_t TREND_COLORS[SCR_MAX_TREND_TAGS] = { 0x3b9eff, 0x4caf50, 0xf0a030, 0xd05ce3 };

/* ===== tags ============================================================ */

typedef struct {
    char           id[SCR_TAG_LEN];
    mdcu_tag_ref_t ref;
    uint32_t       gen;
    bool           ok;
} tag_t;

static void tag_bind(tag_t *t, const char *id)
{
    memset(t, 0, sizeof(*t));
    snprintf(t->id, sizeof(t->id), "%s", id);
}

/* The tag's value; false if the tag is not in the table. */
static bool tag_get(tag_t *t, mdcu_tag_val_t *v, mdcu_tag_desc_t *d)
{
    if (!t->id[0] || !mdcu_pool_is_open()) return false;
    uint32_t gen = mdcu_tag_generation();
    if (t->gen != gen || !t->ok) {
        t->gen = gen;
        t->ok = mdcu_tag_find(t->id, &t->ref) == 0;
    }
    if (!t->ok) return false;
    if ((d && mdcu_tag_desc(&t->ref, d) != 0) || mdcu_tag_read(&t->ref, 0, v) != 0) {
        t->ok = false;
        return false;
    }
    return true;
}

static bool has_value(const mdcu_tag_val_t *v) { return v->age_ms != MDCU_TAG_NEVER; }

/* ===== trend history ===================================================== */

typedef struct {
    tag_t    t;
    float    v[SAMPLES];               /* NAN: no good value at that second */
    uint32_t head, n;                  /* next to write, samples held */
} hist_t;

static hist_t  *hist;
static uint32_t n_hist;

static hist_t *hist_of(const char *id)
{
    for (uint32_t i = 0; i < n_hist; i++)
        if (!strcmp(hist[i].t.id, id)) return &hist[i];
    return NULL;
}

/* One history per tag that a trend uses; histories of tags still used are kept. */
static void hist_rebuild(const scr_config_t *c)
{
    hist_t *nh = NULL;
    uint32_t nn = 0, cap = 0;
    for (uint32_t i = 0; i < c->n_objects; i++) {
        const scr_object_t *o = &c->objects[i];
        if (o->type != SCR_TREND) continue;
        for (int k = 0; k < o->n_tags; k++) {
            bool seen = false;
            for (uint32_t j = 0; j < nn && !seen; j++) seen = !strcmp(nh[j].t.id, o->tags[k]);
            if (seen) continue;
            if (nn == cap) {
                cap = cap ? cap * 2 : 8;
                hist_t *g = realloc(nh, cap * sizeof(*nh));
                if (!g) { free(nh); nh = NULL; nn = 0; goto done; }
                nh = g;
            }
            hist_t *old = hist_of(o->tags[k]);
            if (old) nh[nn] = *old;
            else {
                memset(&nh[nn], 0, sizeof(nh[nn]));
                tag_bind(&nh[nn].t, o->tags[k]);
            }
            nn++;
        }
    }
done:
    free(hist);
    hist = nh;
    n_hist = nn;
}

static void hist_sample(hist_t *h)
{
    mdcu_tag_val_t v;
    float x = NAN;
    if (tag_get(&h->t, &v, NULL) && v.quality == MDCU_Q_GOOD && v.type != MDCU_TT_STR && has_value(&v))
        x = (float)(v.type == MDCU_TT_BOOL ? (double)(v.raw.u != 0) : v.value);
    h->v[h->head] = x;
    h->head = (h->head + 1) % SAMPLES;
    if (h->n < SAMPLES) h->n++;
}

/* Sample i of the last count (0 = the oldest), NAN if there is none. */
static float hist_at(const hist_t *h, uint32_t count, uint32_t i)
{
    uint32_t missing = count > h->n ? count - h->n : 0;
    if (i < missing) return NAN;
    uint32_t back = count - i;                 /* 1 = the newest */
    return h->v[(h->head + SAMPLES - back) % SAMPLES];
}

/* ===== state ============================================================== */

typedef struct {
    scr_object_t     c;                       /* a copy: the config may be reloaded */
    lv_obj_t        *root, *label, *value, *unit, *chip, *dot, *bar, *scale, *needle, *chart, *img, *btn, *btn_label;
    lv_chart_series_t *ser[SCR_MAX_TREND_TAGS];
    hist_t          *hist[SCR_MAX_TREND_TAGS];
    tag_t            tag;
    lv_image_dsc_t   dsc;
    uint8_t         *pic;
    lv_style_t       band[SCR_MAX_BANDS];
    uint8_t          n_band_styles;
    char             tick_txt[6][16];
    const char      *tick_src[7];
    bool             ok;                      /* a current good value */
    double           now;
    mdcu_tag_type_t  type;
} obj_t;

static sv_theme_t   T;
static scr_config_t cfg;
static bool         cfg_tried;
static char         cfg_err[256];
static struct stat  stamp;
static bool         stamp_ok;
static uint32_t     cur;
static obj_t        objs[SCR_MAX_OBJECTS];
static uint32_t     n_objs;
static lv_obj_t    *s_root, *canvas, *bar, *bar_title, *btn_prev, *btn_next, *btn_list, *empty, *list_box;
static tag_t        running;

/* ===== small helpers ========================================================= */

static const lv_font_t *font_of(int px)
{
    switch (px) {
    case 14: return T.font[0];
    case 24: return T.font[2];
    case 32: return T.font[3] ? T.font[3] : T.font[2];
    case 48: return T.font[4] ? T.font[4] : T.font[2];
    default: return T.font[1];
    }
}

static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *f, lv_color_t c)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    return l;
}

static void set_text(lv_obj_t *l, const char *s)
{
    if (l && strcmp(lv_label_get_text(l), s)) lv_label_set_text(l, s);
}

static void set_col(lv_obj_t *l, lv_color_t c)
{
    if (l) lv_obj_set_style_text_color(l, c, 0);
}

static lv_obj_t *chip_create(lv_obj_t *parent)
{
    lv_obj_t *l = text(parent, "", T.font[0], T.muted);
    lv_obj_set_style_pad_hor(l, 8, 0);
    lv_obj_set_style_pad_ver(l, 2, 0);
    lv_obj_set_style_radius(l, 10, 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_20, 0);
    lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
    return l;
}

/* "" hides it; the color is that of the quality, as on the other pages. */
static void chip_set(lv_obj_t *c, const char *s, lv_color_t col)
{
    if (!c) return;
    if (!s[0]) { lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_remove_flag(c, LV_OBJ_FLAG_HIDDEN);
    set_text(c, s);
    lv_obj_set_style_bg_color(c, col, 0);
    set_col(c, lv_color_eq(col, T.off) ? T.muted : col);
}

/* Quality text and color, as menu.c's row_tag. */
static void quality(bool found, const mdcu_tag_val_t *v, char *q, size_t n, lv_color_t *col)
{
    *col = T.off;
    if (!found) { snprintf(q, n, "no tag"); return; }
    unsigned age = v->age_ms / 1000U;
    switch (v->quality) {
    case MDCU_Q_GOOD:  snprintf(q, n, "good"); *col = T.green; break;
    case MDCU_Q_STALE:
        if (age < 120) snprintf(q, n, "stale %u s", age);
        else snprintf(q, n, "stale %u min", age / 60U);
        *col = T.yellow;
        break;
    case MDCU_Q_BAD:
        snprintf(q, n, "%s", v->reason == MDCU_R_NO_CONNECTION ? "no connection" : v->reason == MDCU_R_REJECTED ? "refused" :
                             v->reason == MDCU_R_BAD_TYPE ? "wrong type" : v->reason == MDCU_R_OUT_OF_RANGE ? "out of range" : "bad");
        *col = T.red;
        break;
    default: snprintf(q, n, has_value(v) ? "waiting" : "no data");
    }
}

static void format_value(const obj_t *o, const mdcu_tag_val_t *v, char *s, size_t n)
{
    if (v->type == MDCU_TT_STR) snprintf(s, n, "%.60s", v->str);
    else if (v->type == MDCU_TT_BOOL) snprintf(s, n, "%s", v->raw.u ? "ON" : "OFF");
    else if (o->c.decimals >= 0) snprintf(s, n, "%.*f", o->c.decimals, v->value);
    else snprintf(s, n, "%.7g", v->value);
}

static void format_num(const obj_t *o, double x, char *s, size_t n)
{
    if (o->c.decimals >= 0) snprintf(s, n, "%.*f", o->c.decimals, x);
    else snprintf(s, n, "%.7g", x);
}

static const char *unit_of(const obj_t *o, const mdcu_tag_desc_t *d, bool found)
{
    return o->c.unit[0] ? o->c.unit : found ? d->unit : "";
}

static lv_color_t color_of(const obj_t *o, lv_color_t dflt)
{
    return o->c.has_color ? lv_color_hex(o->c.color) : dflt;
}

/* 0 .. TREND_FULL for min .. max */
static int32_t scaled(const scr_object_t *c, double x)
{
    double f = (x - c->min) / (c->max - c->min);
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return (int32_t)lround(f * TREND_FULL);
}

static bool plc_running(void)
{
    mdcu_tag_val_t v;
    return tag_get(&running, &v, NULL) && v.quality == MDCU_Q_GOOD && v.raw.u != 0;
}

/* ===== the question before a change =========================================== */

static struct {
    lv_obj_t *root, *title, *msg, *ta, *kb, *yes, *no, *no_label, *hint;
    obj_t    *o;
    char      cmd[160];
    bool      busy, keypad;
} q;

static void q_close(void)
{
    if (q.root) lv_obj_delete_async(q.root);
    memset(&q, 0, sizeof(q));
}

static void q_no_cb(lv_event_t *e)
{
    (void)e;
    if (!q.busy) q_close();
}

static void q_yes_cb(lv_event_t *e)
{
    (void)e;
    if (q.busy || !q.cmd[0]) return;
    if (!plc_running()) {
        set_text(q.msg, "Not done: the PLC is not running.");
        set_col(q.msg, T.red);
        return;
    }
    if (pc_send(q.cmd) != 0) {
        set_text(q.msg, "Busy with another PLC command. Try again.");
        set_col(q.msg, T.red);
        return;
    }
    q.busy = true;
    lv_obj_add_state(q.yes, LV_STATE_DISABLED);
    lv_obj_add_state(q.no, LV_STATE_DISABLED);
    set_text(q.msg, "Sending...");
    set_col(q.msg, T.muted);
}

static lv_obj_t *q_button(lv_obj_t *parent, const char *s, lv_color_t bg, lv_color_t fg, lv_event_cb_t cb, lv_obj_t **label)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 190, 56);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = text(b, s, T.font[2], fg);
    lv_obj_center(l);
    if (label) *label = l;
    return b;
}

/* The question box on the top layer, dimming everything else. */
static void q_open(obj_t *o, const char *title, int32_t h)
{
    q_close();
    q.o = o;
    q.root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(q.root);
    lv_obj_set_size(q.root, 800, 480);
    lv_obj_set_style_bg_color(q.root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(q.root, LV_OPA_60, 0);
    lv_obj_add_flag(q.root, LV_OBJ_FLAG_CLICKABLE);         /* nothing below can be tapped */
    lv_obj_t *b = lv_obj_create(q.root);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 460, h);
    lv_obj_align(b, LV_ALIGN_TOP_MID, 0, h > 300 ? 8 : (480 - h) / 2);
    lv_obj_set_style_bg_color(b, T.card, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(b, T.border, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_set_style_pad_all(b, 20, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    q.title = text(b, title, T.font[2], T.text);
    lv_label_set_long_mode(q.title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(q.title, 418);
    q.msg = text(b, "", T.font[1], T.muted);
    lv_label_set_long_mode(q.msg, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(q.msg, 418);
    lv_obj_set_pos(q.msg, 0, 40);
    q.no = q_button(b, "No", T.border, T.text, q_no_cb, &q.no_label);
    lv_obj_align(q.no, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    q.yes = q_button(b, "Yes, change", T.accent, lv_color_white(), q_yes_cb, NULL);
    lv_obj_align(q.yes, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
}

static void ask(obj_t *o, double x)
{
    char v[48], s[200];
    const char *name = o->c.label[0] ? o->c.label : o->c.tags[0];
    if (o->type == MDCU_TT_BOOL) snprintf(v, sizeof(v), "%s", x != 0 ? "ON" : "OFF");
    else format_num(o, x, v, sizeof(v));
    q_open(o, name, 250);
    mdcu_tag_desc_t d;
    mdcu_tag_val_t val;
    bool found = tag_get(&o->tag, &val, &d);
    const char *u = o->type == MDCU_TT_BOOL ? "" : unit_of(o, &d, found);
    snprintf(s, sizeof(s), "Set %s to %s%s%s?", o->c.tags[0], v, u[0] ? " " : "", u);
    set_text(q.msg, s);
    set_col(q.msg, T.text);
    char num[32];                                  /* the shortest text that reads back as x */
    for (int prec = 6; prec <= 17; prec++) {
        snprintf(num, sizeof(num), "%.*g", prec, x);
        if (strtod(num, NULL) == x) break;
    }
    snprintf(q.cmd, sizeof(q.cmd), "set %s %s", o->c.tags[0], num);
}

/* Number input: the keypad first, then the question. */
static void keypad_ready_cb(lv_event_t *e)
{
    (void)e;
    obj_t *o = q.o;
    if (!o || !q.ta) return;
    const char *s = lv_textarea_get_text(q.ta);
    char *end, lim[96], a[32], b[32];
    double x = strtod(s, &end);
    bool whole = o->type != MDCU_TT_F32 && o->type != MDCU_TT_F64;
    format_num(o, o->c.min, a, sizeof(a));
    format_num(o, o->c.max, b, sizeof(b));
    if (!s[0] || *end || !isfinite(x) || x < o->c.min || x > o->c.max || (whole && x != floor(x))) {
        snprintf(lim, sizeof(lim), "Enter a %snumber from %s to %s.", whole ? "whole " : "", a, b);
        set_text(q.hint, lim);
        set_col(q.hint, T.red);
        return;
    }
    ask(o, x);
}

static void keypad_cancel_cb(lv_event_t *e)
{
    (void)e;
    q_close();
}

static void keypad_open(obj_t *o)
{
    char s[96], a[32], b[32];
    const char *name = o->c.label[0] ? o->c.label : o->c.tags[0];
    q_close();
    q.o = o;
    q.keypad = true;
    q.root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(q.root);
    lv_obj_set_size(q.root, 800, 480);
    lv_obj_set_style_bg_color(q.root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(q.root, LV_OPA_60, 0);
    lv_obj_add_flag(q.root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *bx = lv_obj_create(q.root);
    lv_obj_remove_style_all(bx);
    lv_obj_set_size(bx, 460, 200);
    lv_obj_align(bx, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_set_style_bg_color(bx, T.card, 0);
    lv_obj_set_style_bg_opa(bx, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(bx, T.border, 0);
    lv_obj_set_style_border_width(bx, 1, 0);
    lv_obj_set_style_radius(bx, 8, 0);
    lv_obj_set_style_pad_all(bx, 16, 0);
    lv_obj_remove_flag(bx, LV_OBJ_FLAG_SCROLLABLE);
    q.title = text(bx, name, T.font[2], T.text);
    lv_label_set_long_mode(q.title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(q.title, 426);
    q.ta = lv_textarea_create(bx);
    lv_textarea_set_one_line(q.ta, true);
    lv_textarea_set_accepted_chars(q.ta, "0123456789.-");
    lv_textarea_set_max_length(q.ta, 20);
    lv_obj_set_style_text_font(q.ta, T.font[2], 0);
    lv_obj_set_width(q.ta, 426);
    lv_obj_set_pos(q.ta, 0, 40);
    if (o->ok) {
        char v[32];
        format_num(o, o->now, v, sizeof(v));
        lv_textarea_set_text(q.ta, v);
    }
    format_num(o, o->c.min, a, sizeof(a));
    format_num(o, o->c.max, b, sizeof(b));
    mdcu_tag_desc_t d;
    mdcu_tag_val_t val;
    bool found = tag_get(&o->tag, &val, &d);
    const char *u = unit_of(o, &d, found);
    snprintf(s, sizeof(s), "%s to %s%s%s", a, b, u[0] ? " " : "", u);
    q.hint = text(bx, s, T.font[1], T.muted);
    lv_obj_set_pos(q.hint, 0, 100);
    lv_obj_set_width(q.hint, 426);
    lv_label_set_long_mode(q.hint, LV_LABEL_LONG_WRAP);
    q.kb = lv_keyboard_create(q.root);
    lv_keyboard_set_mode(q.kb, LV_KEYBOARD_MODE_NUMBER);
    lv_keyboard_set_textarea(q.kb, q.ta);
    lv_obj_set_size(q.kb, 800, 260);
    lv_obj_align(q.kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_text_font(q.kb, T.font[2], 0);
    lv_obj_add_event_cb(q.kb, keypad_ready_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(q.kb, keypad_cancel_cb, LV_EVENT_CANCEL, NULL);
}

static void obj_clicked_cb(lv_event_t *e)
{
    obj_t *o = lv_event_get_user_data(e);
    if (!o || !plc_running()) return;
    if (o->c.type == SCR_INPUT) { keypad_open(o); return; }
    if (o->c.action == SCR_ACT_TOGGLE) {
        if (!o->ok) return;                        /* the current value is not known */
        ask(o, o->now != 0 ? 0 : 1);
    } else {
        ask(o, o->c.value);
    }
}

/* The answer from plc-runtime. */
static void q_poll(void)
{
    if (!q.busy) return;
    char m[120], s[160];
    pc_state_t st = pc_poll(m, sizeof(m));
    if (st == PC_BUSY || st == PC_IDLE) return;
    if (st == PC_OK) { q_close(); return; }
    snprintf(s, sizeof(s), "Not done: %s", m[0] ? m : "the PLC does not answer");
    set_text(q.msg, s);
    set_col(q.msg, T.red);
    q.busy = false;
    lv_obj_remove_state(q.no, LV_STATE_DISABLED);
    lv_obj_add_flag(q.yes, LV_OBJ_FLAG_HIDDEN);
    set_text(q.no_label, "Close");
}

/* ===== objects ================================================================= */

static void obj_free(obj_t *o)
{
    if (o->pic) {
        lv_image_cache_drop(&o->dsc);
        free(o->pic);
    }
    for (int i = 0; i < o->n_band_styles; i++) lv_style_reset(&o->band[i]);
    memset(o, 0, sizeof(*o));
}

static void load_picture(obj_t *o)
{
    char p[256], err[120];
    snprintf(p, sizeof(p), "%s/%s%s", SCR_PICTURE_DIR, o->c.picture, SCR_PIC_SUFFIX);
    FILE *f = fopen(p, "rb");
    if (!f) return;
    uint8_t *buf = malloc(SCR_PIC_MAX_BYTES + 1);
    size_t n = buf ? fread(buf, 1, SCR_PIC_MAX_BYTES + 1, f) : 0;
    fclose(f);
    uint16_t w, h;
    if (!buf || scr_picture_check(buf, n, &w, &h, err, sizeof(err)) != 0) {
        if (buf) fprintf(stderr, "[HMI] screens: %s: %s\n", p, err);
        free(buf);
        return;
    }
    o->pic = buf;
    o->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    o->dsc.header.cf = LV_COLOR_FORMAT_RGB565A8;
    o->dsc.header.w = w;
    o->dsc.header.h = h;
    o->dsc.header.stride = (uint32_t)w * 2;
    o->dsc.data_size = (uint32_t)w * h * 3;
    o->dsc.data = buf + SCR_PIC_HEADER;
}

static void gauge_create(obj_t *o, lv_obj_t *r)
{
    const scr_object_t *c = &o->c;
    int32_t d = c->w < c->h ? c->w : c->h;
    o->scale = lv_scale_create(r);
    lv_obj_set_size(o->scale, d, d);
    lv_obj_align(o->scale, LV_ALIGN_TOP_MID, 0, 0);
    lv_scale_set_mode(o->scale, LV_SCALE_MODE_ROUND_INNER);
    lv_scale_set_range(o->scale, 0, TREND_FULL);
    lv_scale_set_angle_range(o->scale, 270);
    lv_scale_set_rotation(o->scale, 135);
    lv_scale_set_total_tick_count(o->scale, 26);
    lv_scale_set_major_tick_every(o->scale, 5);
    lv_scale_set_label_show(o->scale, d >= 120);
    for (int i = 0; i <= 5; i++) {
        char v[16];
        format_num(o, c->min + (c->max - c->min) * i / 5.0, v, sizeof(v));
        snprintf(o->tick_txt[i], sizeof(o->tick_txt[i]), "%s", v);
        o->tick_src[i] = o->tick_txt[i];
    }
    o->tick_src[6] = NULL;
    lv_scale_set_text_src(o->scale, o->tick_src);
    lv_obj_set_style_text_font(o->scale, T.font[0], 0);
    lv_obj_set_style_text_color(o->scale, T.muted, 0);
    lv_obj_set_style_line_color(o->scale, T.muted, LV_PART_ITEMS);
    lv_obj_set_style_line_color(o->scale, T.muted, LV_PART_INDICATOR);
    lv_obj_set_style_length(o->scale, 6, LV_PART_ITEMS);
    lv_obj_set_style_length(o->scale, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(o->scale, T.border, LV_PART_MAIN);
    lv_obj_set_style_arc_width(o->scale, 4, LV_PART_MAIN);
    for (int i = 0; i < c->n_bands; i++) {
        lv_style_init(&o->band[i]);
        lv_style_set_arc_color(&o->band[i], lv_color_hex(c->bands[i].color));
        lv_style_set_arc_width(&o->band[i], 6);
        lv_style_set_line_color(&o->band[i], lv_color_hex(c->bands[i].color));
        o->n_band_styles = (uint8_t)(i + 1);
        lv_scale_section_t *s = lv_scale_add_section(o->scale);
        lv_scale_set_section_range(o->scale, s, scaled(c, c->bands[i].from), scaled(c, c->bands[i].to));
        lv_scale_set_section_style_main(o->scale, s, &o->band[i]);
        lv_scale_set_section_style_indicator(o->scale, s, &o->band[i]);
    }
    o->needle = lv_line_create(o->scale);
    lv_obj_set_style_line_width(o->needle, 4, 0);
    lv_obj_set_style_line_color(o->needle, T.text, 0);
    lv_obj_set_style_line_rounded(o->needle, true, 0);
    lv_obj_add_flag(o->needle, LV_OBJ_FLAG_HIDDEN);
    /* label, value and chip in the open bottom of the dial */
    lv_obj_t *col = box(r);
    lv_obj_set_size(col, d - 2 * (d / 5), LV_SIZE_CONTENT);
    lv_obj_align(col, LV_ALIGN_TOP_MID, 0, d * 55 / 100);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    o->value = text(col, "--", d >= 160 ? T.font[2] : T.font[1], T.text);
    if (c->label[0]) o->label = text(col, c->label, T.font[0], T.muted);
    o->chip = chip_create(col);
}

static void obj_create(obj_t *o, const scr_object_t *c)
{
    memset(o, 0, sizeof(*o));
    o->c = *c;
    if (c->n_tags) tag_bind(&o->tag, c->tags[0]);
    lv_obj_t *r = o->root = box(canvas);
    lv_obj_set_pos(r, c->x, c->y);
    lv_obj_set_size(r, c->w, c->h);
    lv_obj_t *row;

    switch (c->type) {
    case SCR_TEXT:
        o->value = text(r, c->text, font_of(c->size), color_of(o, T.text));
        lv_label_set_long_mode(o->value, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(o->value, c->w);
        break;
    case SCR_NUMBER:
    case SCR_TEXT_VALUE:
    case SCR_INPUT:
        lv_obj_set_flex_flow(r, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(r, 2, 0);
        if (c->label[0]) {
            o->label = text(r, c->label, T.font[0], T.muted);
            lv_label_set_long_mode(o->label, LV_LABEL_LONG_DOT);
            lv_obj_set_width(o->label, c->w);
        }
        row = box(r);
        lv_obj_set_size(row, c->w, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 6, 0);
        if (c->type == SCR_INPUT) {                 /* the value in a box that opens the keypad */
            o->btn = box(row);
            lv_obj_add_flag(o->btn, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(o->btn, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_obj_set_style_border_color(o->btn, T.accent, 0);
            lv_obj_set_style_border_width(o->btn, 1, 0);
            lv_obj_set_style_radius(o->btn, 6, 0);
            lv_obj_set_style_pad_hor(o->btn, 10, 0);
            lv_obj_set_style_pad_ver(o->btn, 4, 0);
            lv_obj_set_style_bg_color(o->btn, T.pressed, LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(o->btn, LV_OPA_COVER, LV_STATE_PRESSED);
            lv_obj_set_style_opa(o->btn, LV_OPA_40, LV_STATE_DISABLED);
            lv_obj_set_ext_click_area(o->btn, 8);
            lv_obj_add_event_cb(o->btn, obj_clicked_cb, LV_EVENT_CLICKED, o);
            o->value = text(o->btn, "--", font_of(c->size), T.text);
        } else {
            o->value = text(row, "--", font_of(c->size), color_of(o, T.text));
            if (c->type == SCR_TEXT_VALUE) {
                lv_label_set_long_mode(o->value, LV_LABEL_LONG_DOT);
                lv_obj_set_style_max_width(o->value, c->w - 80 > 40 ? c->w - 80 : 40, 0);
            }
        }
        if (c->type != SCR_TEXT_VALUE) o->unit = text(row, "", T.font[1], T.muted);
        o->chip = chip_create(row);
        break;
    case SCR_LAMP: {
        lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(r, 8, 0);
        int32_t d = c->size + 2;
        if (d > c->h) d = c->h;
        o->dot = box(r);
        lv_obj_set_size(o->dot, d, d);
        lv_obj_set_style_radius(o->dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(o->dot, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(o->dot, lv_color_hex(c->off_color), 0);
        if (c->label[0]) {
            o->label = text(r, c->label, font_of(c->size), T.text);
            lv_label_set_long_mode(o->label, LV_LABEL_LONG_DOT);
            lv_obj_set_flex_grow(o->label, 1);
        }
        o->chip = chip_create(r);
        break;
    }
    case SCR_BAR:
        row = box(r);
        lv_obj_set_size(row, c->w, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 6, 0);
        o->label = text(row, c->label, T.font[0], T.muted);
        lv_label_set_long_mode(o->label, LV_LABEL_LONG_DOT);
        lv_obj_set_flex_grow(o->label, 1);
        o->value = text(row, "", T.font[0], T.text);
        o->chip = chip_create(row);
        o->bar = lv_bar_create(r);
        lv_bar_set_range(o->bar, 0, TREND_FULL);
        lv_obj_set_size(o->bar, c->w, c->h - 22 > 8 ? c->h - 22 : 8);
        lv_obj_align(o->bar, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        lv_obj_set_style_radius(o->bar, 4, 0);
        lv_obj_set_style_radius(o->bar, 4, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(o->bar, T.off, 0);
        lv_obj_set_style_bg_opa(o->bar, LV_OPA_50, 0);
        lv_obj_set_style_bg_color(o->bar, color_of(o, T.accent), LV_PART_INDICATOR);
        break;
    case SCR_GAUGE:
        gauge_create(o, r);
        break;
    case SCR_TREND: {
        row = box(r);
        lv_obj_set_size(row, c->w, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_column(row, 10, 0);
        if (c->label[0]) o->label = text(row, c->label, T.font[0], T.muted);
        for (int i = 0; i < c->n_tags; i++) text(row, c->tags[i], T.font[0], lv_color_hex(TREND_COLORS[i]));
        o->chip = chip_create(row);
        lv_obj_update_layout(row);
        int32_t top = lv_obj_get_height(row) + 2;
        char a[24], b[24];
        format_num(o, c->max, a, sizeof(a));
        format_num(o, c->min, b, sizeof(b));
        lv_obj_t *hi = text(r, a, T.font[0], T.muted), *lo = text(r, b, T.font[0], T.muted);
        lv_obj_align(hi, LV_ALIGN_TOP_LEFT, 0, top);
        lv_obj_align(lo, LV_ALIGN_BOTTOM_LEFT, 0, 0);
        lv_obj_update_layout(hi);
        int32_t lw = lv_obj_get_width(hi) > lv_obj_get_width(lo) ? lv_obj_get_width(hi) : lv_obj_get_width(lo);
        o->chart = lv_chart_create(r);
        lv_obj_set_size(o->chart, c->w - lw - 6, c->h - top > 20 ? c->h - top : 20);
        lv_obj_align(o->chart, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
        lv_chart_set_type(o->chart, LV_CHART_TYPE_LINE);
        lv_chart_set_axis_range(o->chart, LV_CHART_AXIS_PRIMARY_Y, 0, TREND_FULL);
        lv_chart_set_div_line_count(o->chart, 3, 0);
        uint32_t pts = (uint32_t)c->minutes * 60;
        lv_chart_set_point_count(o->chart, pts);
        lv_chart_set_update_mode(o->chart, LV_CHART_UPDATE_MODE_SHIFT);
        lv_obj_set_style_bg_opa(o->chart, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(o->chart, T.border, 0);
        lv_obj_set_style_border_width(o->chart, 1, 0);
        lv_obj_set_style_line_color(o->chart, T.border, 0);
        lv_obj_set_style_pad_all(o->chart, 2, 0);
        lv_obj_set_style_size(o->chart, 0, 0, LV_PART_INDICATOR);       /* no dots */
        lv_obj_set_style_line_width(o->chart, 2, LV_PART_ITEMS);
        for (int i = 0; i < c->n_tags; i++) {
            o->ser[i] = lv_chart_add_series(o->chart, lv_color_hex(TREND_COLORS[i]), LV_CHART_AXIS_PRIMARY_Y);
            o->hist[i] = hist_of(c->tags[i]);
            for (uint32_t k = 0; k < pts; k++) {
                float x = o->hist[i] ? hist_at(o->hist[i], pts, k) : NAN;
                lv_chart_set_next_value(o->chart, o->ser[i], isnan(x) ? LV_CHART_POINT_NONE : scaled(c, x));
            }
        }
        break;
    }
    case SCR_PICTURE:
        load_picture(o);
        if (o->pic) {
            o->img = lv_image_create(r);
            lv_image_set_src(o->img, &o->dsc);
            lv_obj_center(o->img);
        } else {
            lv_obj_set_style_border_color(r, T.border, 0);
            lv_obj_set_style_border_width(r, 1, 0);
            lv_obj_center(text(r, "no picture", T.font[0], T.muted));
        }
        break;
    case SCR_BUTTON:
        o->btn = lv_button_create(r);
        lv_obj_set_size(o->btn, c->w, c->h);
        lv_obj_set_style_bg_color(o->btn, color_of(o, T.accent), 0);
        lv_obj_set_style_radius(o->btn, 8, 0);
        lv_obj_set_style_shadow_width(o->btn, 0, 0);
        lv_obj_set_style_opa(o->btn, LV_OPA_40, LV_STATE_DISABLED);
        lv_obj_add_event_cb(o->btn, obj_clicked_cb, LV_EVENT_CLICKED, o);
        o->btn_label = text(o->btn, c->label, c->h >= 48 ? T.font[2] : T.font[1], lv_color_white());
        lv_label_set_long_mode(o->btn_label, LV_LABEL_LONG_DOT);
        lv_obj_set_style_max_width(o->btn_label, c->w - 12, 0);
        lv_obj_center(o->btn_label);
        o->dot = box(o->btn);                      /* ON / OFF of a toggle */
        lv_obj_set_size(o->dot, 10, 10);
        lv_obj_set_style_radius(o->dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(o->dot, LV_OPA_COVER, 0);
        lv_obj_align(o->dot, LV_ALIGN_TOP_RIGHT, 2, -2);
        if (c->action != SCR_ACT_TOGGLE) lv_obj_add_flag(o->dot, LV_OBJ_FLAG_HIDDEN);
        o->chip = chip_create(r);                  /* only if the variable is not there */
        lv_obj_align(o->chip, LV_ALIGN_BOTTOM_MID, 0, 0);
        break;
    default:
        break;
    }
}

static void obj_update(obj_t *o, bool plc_ok)
{
    const scr_object_t *c = &o->c;
    if (!c->n_tags || c->type == SCR_TREND) return;
    mdcu_tag_val_t v;
    mdcu_tag_desc_t d;
    memset(&v, 0, sizeof(v));
    memset(&d, 0, sizeof(d));
    bool found = tag_get(&o->tag, &v, &d);
    bool good = found && v.quality == MDCU_Q_GOOD, val = found && has_value(&v);
    char q[32], s[96];
    lv_color_t qc;
    quality(found, &v, q, sizeof(q), &qc);
    o->ok = good && v.type != MDCU_TT_STR;
    o->now = v.type == MDCU_TT_BOOL ? (double)(v.raw.u != 0) : v.value;
    o->type = found ? (mdcu_tag_type_t)d.type : MDCU_TT_F64;
    lv_color_t vc = good ? color_of(o, T.text) : T.muted;    /* a value that is not good is dimmed */

    switch (c->type) {
    case SCR_NUMBER:
    case SCR_TEXT_VALUE:
    case SCR_INPUT:
        if (val) format_value(o, &v, s, sizeof(s));
        else snprintf(s, sizeof(s), "--");
        set_text(o->value, s);
        set_col(o->value, c->type == SCR_INPUT ? (good ? T.text : T.muted) : vc);
        if (o->unit) set_text(o->unit, v.type == MDCU_TT_BOOL ? "" : unit_of(o, &d, found));
        chip_set(o->chip, q, qc);
        if (o->btn) {
            if (plc_ok && found) lv_obj_remove_state(o->btn, LV_STATE_DISABLED);
            else lv_obj_add_state(o->btn, LV_STATE_DISABLED);
        }
        break;
    case SCR_LAMP: {
        bool on = false;
        if (val && v.type != MDCU_TT_STR) on = c->has_limit ? o->now >= c->limit : o->now != 0;
        lv_obj_set_style_bg_color(o->dot, lv_color_hex(on ? c->on_color : c->off_color), 0);
        lv_obj_set_style_bg_opa(o->dot, good ? LV_OPA_COVER : LV_OPA_40, 0);
        if (o->label) set_col(o->label, good ? T.text : T.muted);
        chip_set(o->chip, good ? "" : q, qc);
        break;
    }
    case SCR_BAR:
        if (val && v.type != MDCU_TT_STR) {
            char n[48];
            format_num(o, o->now, n, sizeof(n));
            const char *u = unit_of(o, &d, found);
            snprintf(s, sizeof(s), "%s%s%s", n, u[0] ? " " : "", u);
            lv_bar_set_value(o->bar, scaled(c, o->now), LV_ANIM_OFF);
        } else {
            snprintf(s, sizeof(s), "--");
            lv_bar_set_value(o->bar, 0, LV_ANIM_OFF);
        }
        set_text(o->value, s);
        set_col(o->value, vc);
        lv_obj_set_style_bg_opa(o->bar, good ? LV_OPA_COVER : LV_OPA_40, LV_PART_INDICATOR);
        chip_set(o->chip, good ? "" : q, qc);
        break;
    case SCR_GAUGE: {
        int32_t dd = lv_obj_get_width(o->scale);
        if (val && v.type != MDCU_TT_STR) {
            char n[48];
            format_num(o, o->now, n, sizeof(n));
            const char *u = unit_of(o, &d, found);
            snprintf(s, sizeof(s), "%s%s%s", n, u[0] ? " " : "", u);
            lv_obj_remove_flag(o->needle, LV_OBJ_FLAG_HIDDEN);
            lv_scale_set_line_needle_value(o->scale, o->needle, dd / 2 - 14, scaled(c, o->now));
        } else {
            snprintf(s, sizeof(s), "--");
            lv_obj_add_flag(o->needle, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_line_color(o->needle, good ? T.text : T.muted, 0);
        set_text(o->value, s);
        set_col(o->value, vc);
        chip_set(o->chip, q, qc);
        break;
    }
    case SCR_BUTTON:
        if (plc_ok && found && (c->action != SCR_ACT_TOGGLE || o->ok)) lv_obj_remove_state(o->btn, LV_STATE_DISABLED);
        else lv_obj_add_state(o->btn, LV_STATE_DISABLED);
        if (c->action == SCR_ACT_TOGGLE)
            lv_obj_set_style_bg_color(o->dot, o->ok && o->now != 0 ? T.green : T.off, 0);
        chip_set(o->chip, found ? "" : q, qc);
        break;
    default:
        break;
    }
}

/* A new sample at the right end of each trend on the page. */
static void trends_push(void)
{
    for (uint32_t i = 0; i < n_objs; i++) {
        obj_t *o = &objs[i];
        if (o->c.type != SCR_TREND) continue;
        bool all_good = true;
        for (int k = 0; k < o->c.n_tags; k++) {
            float x = o->hist[k] ? hist_at(o->hist[k], 1, 0) : NAN;
            all_good &= !isnan(x);
            lv_chart_set_next_value(o->chart, o->ser[k], isnan(x) ? LV_CHART_POINT_NONE : scaled(&o->c, x));
        }
        chip_set(o->chip, all_good ? "" : "no value", all_good ? T.off : T.yellow);
    }
}

/* ===== the page and its bar ======================================================= */

static void bar_update(void)
{
    char s[96];
    bool any = cfg.n_pages > 0;
    if (any) snprintf(s, sizeof(s), "%s, page %u of %u", cfg.pages[cur].name, cur + 1, cfg.n_pages);
    else s[0] = '\0';
    set_text(bar_title, s);
    lv_obj_t *b[3] = { btn_prev, btn_list, btn_next };
    for (int i = 0; i < 3; i++) {
        bool on = any && (i == 1 || cfg.n_pages > 1);
        if (on) lv_obj_remove_state(b[i], LV_STATE_DISABLED);
        else lv_obj_add_state(b[i], LV_STATE_DISABLED);
    }
    if (any) lv_obj_remove_flag(bar, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(bar, LV_OBJ_FLAG_HIDDEN);
}

static void page_build(void)
{
    sv_list(false);
    if (q.root) q_close();
    lv_obj_clean(canvas);                          /* first the images, then their pixels */
    for (uint32_t i = 0; i < n_objs; i++) obj_free(&objs[i]);
    n_objs = 0;
    if (!cfg.n_pages) {
        empty = text(canvas, cfg_err[0] ? "The pages could not be read" : "No screens set up", T.font[2], T.muted);
        lv_obj_align(empty, LV_ALIGN_CENTER, 0, cfg_err[0] ? -20 : 20);
        if (cfg_err[0]) {
            lv_obj_t *l = text(canvas, cfg_err, T.font[0], T.muted);
            lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
            lv_obj_set_width(l, SV_PAGE_W - 80);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_align(l, LV_ALIGN_CENTER, 0, 30);
        } else {
            lv_obj_t *l = text(canvas, "Pages are made on the web page, under Configuration > Screens.", T.font[1], T.muted);
            lv_obj_align(l, LV_ALIGN_CENTER, 0, 60);
        }
        bar_update();
        return;
    }
    if (cur >= cfg.n_pages) cur = 0;
    uint32_t n;
    const scr_object_t *o = scr_page_objects(&cfg, cur, &n);
    bool plc_ok = plc_running();
    for (uint32_t i = 0; i < n; i++) {
        obj_create(&objs[i], &o[i]);
        n_objs = i + 1;
        obj_update(&objs[i], plc_ok);
    }
    bar_update();
}

bool sv_show_page(uint32_t i)
{
    if (i >= cfg.n_pages) return false;
    cur = i;
    if (canvas) page_build();
    return true;
}

static void prev_cb(lv_event_t *e) { (void)e; if (cfg.n_pages) sv_show_page((cur + cfg.n_pages - 1) % cfg.n_pages); }
static void next_cb(lv_event_t *e) { (void)e; if (cfg.n_pages) sv_show_page((cur + 1) % cfg.n_pages); }
static void list_pick_cb(lv_event_t *e) { sv_show_page((uint32_t)(uintptr_t)lv_event_get_user_data(e)); }
static void list_cb(lv_event_t *e) { (void)e; sv_list(!list_box); }

void sv_list(bool open)
{
    if (list_box) { lv_obj_delete(list_box); list_box = NULL; }
    if (!open || !cfg.n_pages || !s_root) return;
    list_box = lv_obj_create(s_root);
    lv_obj_remove_style_all(list_box);
    int32_t rows = cfg.n_pages < 8 ? (int32_t)cfg.n_pages : 8;
    lv_obj_set_size(list_box, 360, rows * 48 + 2);
    lv_obj_align(list_box, LV_ALIGN_BOTTOM_MID, 0, -BAR_H - 4);
    lv_obj_set_style_bg_color(list_box, T.card, 0);
    lv_obj_set_style_bg_opa(list_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(list_box, T.accent, 0);
    lv_obj_set_style_border_width(list_box, 1, 0);
    lv_obj_set_style_radius(list_box, 8, 0);
    lv_obj_set_style_clip_corner(list_box, true, 0);
    lv_obj_set_flex_flow(list_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list_box, LV_DIR_VER);
    for (uint32_t i = 0; i < cfg.n_pages; i++) {
        lv_obj_t *r = box(list_box);
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(r, lv_pct(100), 48);
        lv_obj_set_style_pad_hor(r, 14, 0);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_color(r, T.border, 0);
        lv_obj_set_style_border_width(r, i + 1 < cfg.n_pages ? 1 : 0, 0);
        lv_obj_set_style_bg_color(r, T.pressed, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_STATE_PRESSED);
        if (i == cur) {
            lv_obj_set_style_bg_color(r, T.pressed, 0);
            lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        }
        lv_obj_add_event_cb(r, list_pick_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        char s[48];
        snprintf(s, sizeof(s), "%u  %s", i + 1, cfg.pages[i].name);
        lv_obj_t *l = text(r, s, T.font[1], i == cur ? T.accent : T.text);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_width(l, 320);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    }
    if (cur >= 4) lv_obj_scroll_to_y(list_box, (int32_t)(cur - 3) * 48, LV_ANIM_OFF);
}

static lv_obj_t *bar_button(lv_obj_t *parent, const char *sym, lv_event_cb_t cb)
{
    lv_obj_t *b = box(parent);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(b, 72, BAR_H);
    lv_obj_set_style_bg_color(b, T.pressed, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_opa(b, LV_OPA_30, LV_STATE_DISABLED);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_center(text(b, sym, T.font[2], T.accent));
    return b;
}

/* ===== the file ======================================================================= */

static bool file_changed(void)
{
    struct stat st;
    bool ok = stat(SCR_CONFIG_FILE, &st) == 0;
    bool changed = ok != stamp_ok || (ok && (st.st_mtim.tv_sec != stamp.st_mtim.tv_sec || st.st_mtim.tv_nsec != stamp.st_mtim.tv_nsec ||
                                            st.st_size != stamp.st_size || st.st_ino != stamp.st_ino));
    stamp_ok = ok;
    if (ok) stamp = st;
    return changed;
}

/* A file that does not pass the checks leaves the pages as they were (design 05 §11). */
static void load(void)
{
    scr_config_t n;
    char err[256];
    scr_init(&n);
    if (scr_load(SCR_CONFIG_FILE, &n, err, sizeof(err)) != 0) {
        fprintf(stderr, "[HMI] screens: %s; the pages stay as they were\n", err);
        if (!cfg.n_pages) snprintf(cfg_err, sizeof(cfg_err), "%s", err);
        scr_free(&n);
        return;
    }
    char old[SCR_NAME_LEN] = "";
    if (cur < cfg.n_pages) snprintf(old, sizeof(old), "%s", cfg.pages[cur].name);
    if (q.root) q_close();                         /* its object is about to go */
    scr_free(&cfg);                                /* objs keep copies; page_build() follows */
    cfg = n;
    cfg_err[0] = '\0';
    hist_rebuild(&cfg);
    /* stay on the page with the same name, else the same number, else the first */
    uint32_t k = cur < cfg.n_pages ? cur : 0;
    for (uint32_t i = 0; old[0] && i < cfg.n_pages; i++)
        if (!strcmp(cfg.pages[i].name, old)) { k = i; break; }
    cur = k;
    fprintf(stderr, "[HMI] screens: %u pages, %u objects\n", cfg.n_pages, cfg.n_objects);
}

/* ===== interface ========================================================================= */

void sv_create(lv_obj_t *parent, const sv_theme_t *theme)
{
    T = *theme;
    if (!cfg_tried) {
        cfg_tried = true;
        scr_init(&cfg);
        tag_bind(&running, RUNNING_TAG);
        file_changed();
        load();
    }
    /* the old objects went with the old screen */
    for (uint32_t i = 0; i < n_objs; i++) obj_free(&objs[i]);
    n_objs = 0;
    list_box = NULL;
    memset(&q, 0, sizeof(q));

    s_root = box(parent);
    lv_obj_set_size(s_root, SV_PAGE_W, SV_PAGE_H);
    lv_obj_set_pos(s_root, 0, 0);
    canvas = box(s_root);
    lv_obj_set_size(canvas, SCR_CANVAS_W, SCR_CANVAS_H);
    lv_obj_set_style_clip_corner(canvas, true, 0);
    bar = box(s_root);
    lv_obj_set_size(bar, SV_PAGE_W, BAR_H);
    lv_obj_set_pos(bar, 0, SCR_CANVAS_H);
    lv_obj_set_style_bg_color(bar, T.card, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(bar, T.border, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    btn_prev = bar_button(bar, LV_SYMBOL_LEFT, prev_cb);
    lv_obj_align(btn_prev, LV_ALIGN_LEFT_MID, 0, 0);
    btn_next = bar_button(bar, LV_SYMBOL_RIGHT, next_cb);
    lv_obj_align(btn_next, LV_ALIGN_RIGHT_MID, 0, 0);
    btn_list = bar_button(bar, LV_SYMBOL_LIST, list_cb);
    lv_obj_align(btn_list, LV_ALIGN_RIGHT_MID, -72, 0);
    bar_title = text(bar, "", T.font[1], T.text);
    lv_label_set_long_mode(bar_title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(bar_title, SV_PAGE_W - 3 * 72 - 24);
    lv_obj_align(bar_title, LV_ALIGN_LEFT_MID, 84, 0);
    page_build();
}

void sv_update(void)
{
    if (!canvas) return;
    bool plc_ok = plc_running();
    for (uint32_t i = 0; i < n_objs; i++) obj_update(&objs[i], plc_ok);
    q_poll();
}

void sv_second(void)
{
    if (!cfg_tried) return;
    if (file_changed()) {
        load();
        if (canvas) page_build();
    }
    for (uint32_t i = 0; i < n_hist; i++) hist_sample(&hist[i]);
    if (canvas) trends_push();
}

/* ===== for the tests ======================================================================= */

int sv_test_tap(uint32_t i)
{
    if (i >= n_objs || !objs[i].btn) return -1;
    if (lv_obj_has_state(objs[i].btn, LV_STATE_DISABLED)) return 0;
    lv_obj_send_event(objs[i].btn, LV_EVENT_CLICKED, NULL);
    return 1;
}

void sv_test_keypad(const char *s)
{
    if (!q.ta || !q.kb) return;
    lv_textarea_set_text(q.ta, s);
    lv_obj_send_event(q.kb, LV_EVENT_READY, NULL);
}

void sv_test_yes(void)
{
    if (q.yes) lv_obj_send_event(q.yes, LV_EVENT_CLICKED, NULL);
}

int sv_test_state(char *msg, size_t n)
{
    if (msg && n) snprintf(msg, n, "%s", q.msg ? lv_label_get_text(q.msg) : q.hint ? lv_label_get_text(q.hint) : "");
    if (!q.root) return 0;
    if (q.busy) return 3;
    return q.keypad ? 1 : 2;
}

