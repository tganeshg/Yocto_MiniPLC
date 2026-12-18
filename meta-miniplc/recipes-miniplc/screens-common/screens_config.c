/* User pages for the display: parse, check, write back (design 05 §5, §6). */
#include "screens_config.h"

#include <json-c/json.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const TYPE_NAMES[SCR_TYPE_COUNT] = {
    "text", "number", "text_value", "lamp", "bar", "gauge", "trend", "picture", "button", "input",
};

/* What each type needs (N) or may have (M); anything else is ignored. */
enum { F_TEXT, F_TAG, F_TAGS, F_LABEL, F_UNIT, F_DEC, F_SIZE, F_COLOR, F_LAMP, F_RANGE,
       F_BANDS, F_MINUTES, F_PICTURE, F_ACTION, F_COUNT };
#define N 2
#define M 1
static const uint8_t FIELDS[SCR_TYPE_COUNT][F_COUNT] = {
    /*             text tag tags label unit dec size color lamp range bands min pic act */
    [SCR_TEXT]       = { N, 0, 0, 0, 0, 0, M, M, 0, 0, 0, 0, 0, 0 },
    [SCR_NUMBER]     = { 0, N, 0, M, M, M, M, M, 0, 0, 0, 0, 0, 0 },
    [SCR_TEXT_VALUE] = { 0, N, 0, M, 0, 0, M, M, 0, 0, 0, 0, 0, 0 },
    [SCR_LAMP]       = { 0, N, 0, M, 0, 0, M, 0, M, 0, 0, 0, 0, 0 },
    [SCR_BAR]        = { 0, N, 0, M, M, M, 0, M, 0, N, 0, 0, 0, 0 },
    [SCR_GAUGE]      = { 0, N, 0, M, M, M, 0, 0, 0, N, M, 0, 0, 0 },
    [SCR_TREND]      = { 0, 0, N, M, 0, 0, 0, 0, 0, N, 0, M, 0, 0 },
    [SCR_PICTURE]    = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, N, 0 },
    [SCR_BUTTON]     = { 0, N, 0, N, 0, 0, 0, M, 0, 0, 0, 0, 0, N },
    [SCR_INPUT]      = { 0, N, 0, M, M, M, M, 0, 0, N, 0, 0, 0, 0 },
};

/* ---- small checks --------------------------------------------------------- */

static int fail(char *err, size_t n, const char *field, const char *fmt, ...)
{
    char why[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof(why), fmt, ap);
    va_end(ap);
    if (err && n) snprintf(err, n, "%s: %s", field, why);
    return -1;
}

/* 'a-z 0-9 _' words separated by single dots (same rule as mdcu_tag.c). */
static bool tag_id_ok(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= SCR_TAG_LEN) return false;
    for (const char *p = s; *p; p++) {
        if (*p == '.') {
            if (p == s || p[1] == '.' || p[1] == '\0') return false;
        } else if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) {
            return false;
        }
    }
    return true;
}

bool scr_picture_name_ok(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= SCR_PICTURE_LEN) return false;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_' || s[i] == '-'))
            return false;
    return true;
}

/* Valid UTF-8 without control characters. */
static bool text_ok(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        unsigned c = *p;
        int more;
        if (c < 0x20 || c == 0x7F) return false;
        if (c < 0x80) { p++; continue; }
        if (c >= 0xC2 && c <= 0xDF) more = 1;
        else if (c >= 0xE0 && c <= 0xEF) more = 2;
        else if (c >= 0xF0 && c <= 0xF4) more = 3;
        else return false;
        unsigned cp = c & (0x3F >> more);
        for (int i = 1; i <= more; i++) {
            if ((p[i] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (p[i] & 0x3F);
        }
        if ((more == 2 && cp < 0x800) || (more == 3 && (cp < 0x10000 || cp > 0x10FFFF)) ||
            (cp >= 0xD800 && cp <= 0xDFFF) || (cp >= 0x80 && cp < 0xA0))
            return false;
        p += more + 1;
    }
    return true;
}

static bool size_ok(long long s) { return s == 14 || s == 16 || s == 24 || s == 32 || s == 48; }

/* ---- typed getters: absent = not set, wrong type = error ------------------- */

typedef struct {
    char  *err;
    size_t en;
    char   path[64];       /* "pages[2].objects[5]." */
} ctx_t;

static int cfail(ctx_t *x, const char *key, const char *fmt, ...)
{
    char f[96], why[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof(why), fmt, ap);
    va_end(ap);
    snprintf(f, sizeof(f), "%s%s", x->path, key);
    size_t n = strlen(f);
    if (!key[0] && n && f[n - 1] == '.') f[n - 1] = '\0';     /* "pages[0].objects[2]: ..." */
    return fail(x->err, x->en, f, "%s", why);
}

static struct json_object *get(struct json_object *o, const char *key)
{
    struct json_object *v;
    if (!json_object_object_get_ex(o, key, &v) || json_object_is_type(v, json_type_null)) return NULL;
    return v;
}

/* 1 = present, 0 = absent, -1 = error */
static int get_int(ctx_t *x, struct json_object *o, const char *key, long long lo, long long hi, long long *out)
{
    struct json_object *v = get(o, key);
    if (!v) return 0;
    if (!json_object_is_type(v, json_type_int)) return cfail(x, key, "must be a whole number");
    long long n = json_object_get_int64(v);
    if (n < lo || n > hi) return cfail(x, key, "must be %lld to %lld", lo, hi);
    *out = n;
    return 1;
}

static int get_num(ctx_t *x, struct json_object *o, const char *key, double *out)
{
    struct json_object *v = get(o, key);
    if (!v) return 0;
    if (!json_object_is_type(v, json_type_int) && !json_object_is_type(v, json_type_double))
        return cfail(x, key, "must be a number");
    double d = json_object_get_double(v);
    if (!isfinite(d)) return cfail(x, key, "must be a number");
    *out = d;
    return 1;
}

static int get_str(ctx_t *x, struct json_object *o, const char *key, char *out, size_t n, bool need)
{
    struct json_object *v = get(o, key);
    if (!v) return need ? cfail(x, key, "is required") : 0;
    if (!json_object_is_type(v, json_type_string)) return cfail(x, key, "must be text");
    const char *s = json_object_get_string(v);
    if (strlen(s) >= n) return cfail(x, key, "at most %zu bytes", n - 1);
    if (!text_ok(s)) return cfail(x, key, "has a character that is not allowed");
    if (need && !s[0]) return cfail(x, key, "is required");
    snprintf(out, n, "%s", s);
    return 1;
}

static int get_color(ctx_t *x, struct json_object *o, const char *key, uint32_t *out)
{
    char s[16];
    int r = get_str(x, o, key, s, sizeof(s), false);
    if (r <= 0) return r;
    if (strlen(s) != 7 || s[0] != '#' || strspn(s + 1, "0123456789abcdefABCDEF") != 6)
        return cfail(x, key, "must be a color like #4caf50");
    *out = (uint32_t)strtoul(s + 1, NULL, 16);
    return 1;
}

static int get_tag(ctx_t *x, struct json_object *o, const char *key, char *out, bool writes)
{
    int r = get_str(x, o, key, out, SCR_TAG_LEN, true);
    if (r < 0) return r;
    if (!tag_id_ok(out)) return cfail(x, key, "'%s' is not a tag name", out);
    if (writes && strncmp(out, SCR_WRITE_PREFIX, strlen(SCR_WRITE_PREFIX)) != 0)
        return cfail(x, key, "the display may only change PLC variables (plc.*), not '%s'", out);
    return 1;
}

/* ---- one object --------------------------------------------------------------- */

static int parse_object(ctx_t *x, struct json_object *o, scr_object_t *ob)
{
    memset(ob, 0, sizeof(*ob));
    ob->decimals = -1;
    ob->size = SCR_DEFAULT_SIZE;
    ob->on_color = SCR_DEFAULT_ON;
    ob->off_color = SCR_DEFAULT_OFF;
    ob->minutes = SCR_TREND_MINUTES;
    if (!json_object_is_type(o, json_type_object)) return cfail(x, "", "must be an object");

    char tn[16];
    if (get_str(x, o, "type", tn, sizeof(tn), true) < 0) return -1;
    int t = -1;
    for (int i = 0; i < SCR_TYPE_COUNT; i++)
        if (!strcmp(tn, TYPE_NAMES[i])) t = i;
    if (t < 0) return cfail(x, "type", "'%s' is not an object type", tn);
    ob->type = (scr_type_t)t;
    const uint8_t *f = FIELDS[t];

    long long v;
    const char *xy[4] = { "x", "y", "w", "h" };
    int16_t *dst[4] = { &ob->x, &ob->y, &ob->w, &ob->h };
    for (int i = 0; i < 4; i++) {
        long long lim = i % 2 ? SCR_CANVAS_H : SCR_CANVAS_W;
        int r = get_int(x, o, xy[i], i < 2 ? 0 : SCR_MIN_SIZE, i < 2 ? lim - SCR_MIN_SIZE : lim, &v);
        if (r < 0) return -1;
        if (r == 0) return cfail(x, xy[i], "is required");
        *dst[i] = (int16_t)v;
    }
    if (ob->x + ob->w > SCR_CANVAS_W) return cfail(x, "w", "the object goes past the right edge (x + w > %d)", SCR_CANVAS_W);
    if (ob->y + ob->h > SCR_CANVAS_H) return cfail(x, "h", "the object goes past the bottom edge (y + h > %d)", SCR_CANVAS_H);

    if (f[F_TEXT] && get_str(x, o, "text", ob->text, sizeof(ob->text), true) < 0) return -1;
    if (f[F_LABEL] && get_str(x, o, "label", ob->label, sizeof(ob->label), f[F_LABEL] == N) < 0) return -1;
    if (f[F_UNIT] && get_str(x, o, "unit", ob->unit, sizeof(ob->unit), false) < 0) return -1;
    if (f[F_TAG]) {
        if (get_tag(x, o, "tag", ob->tags[0], scr_writes(ob)) < 0) return -1;
        ob->n_tags = 1;
    }
    if (f[F_TAGS]) {
        struct json_object *a = get(o, "tags");
        if (!a) return cfail(x, "tags", "is required");
        if (!json_object_is_type(a, json_type_array)) return cfail(x, "tags", "must be a list");
        size_t n = json_object_array_length(a);
        if (n < 1 || n > SCR_MAX_TREND_TAGS) return cfail(x, "tags", "1 to %d tags", SCR_MAX_TREND_TAGS);
        for (size_t i = 0; i < n; i++) {
            struct json_object *e = json_object_array_get_idx(a, i);
            char key[16];
            snprintf(key, sizeof(key), "tags[%zu]", i);
            if (!json_object_is_type(e, json_type_string)) return cfail(x, key, "must be a tag name");
            const char *s = json_object_get_string(e);
            if (strlen(s) >= SCR_TAG_LEN || !tag_id_ok(s)) return cfail(x, key, "'%.40s' is not a tag name", s);
            snprintf(ob->tags[i], SCR_TAG_LEN, "%s", s);
        }
        ob->n_tags = (uint8_t)n;
    }
    if (f[F_DEC]) {
        int r = get_int(x, o, "decimals", 0, SCR_MAX_DECIMALS, &v);
        if (r < 0) return -1;
        if (r) ob->decimals = (int8_t)v;
    }
    if (f[F_SIZE]) {
        int r = get_int(x, o, "size", 0, 1000, &v);
        if (r < 0) return -1;
        if (r && !size_ok(v)) return cfail(x, "size", "must be 14, 16, 24, 32 or 48");
        if (r) ob->size = (uint8_t)v;
    }
    if (f[F_COLOR]) {
        int r = get_color(x, o, "color", &ob->color);
        if (r < 0) return -1;
        ob->has_color = r > 0;
    }
    if (f[F_LAMP]) {
        if (get_color(x, o, "onColor", &ob->on_color) < 0) return -1;
        if (get_color(x, o, "offColor", &ob->off_color) < 0) return -1;
        int r = get_num(x, o, "limit", &ob->limit);
        if (r < 0) return -1;
        ob->has_limit = r > 0;
    }
    if (f[F_RANGE]) {
        int r1 = get_num(x, o, "min", &ob->min);
        if (r1 < 0) return -1;
        if (!r1) return cfail(x, "min", "is required");
        int r2 = get_num(x, o, "max", &ob->max);
        if (r2 < 0) return -1;
        if (!r2) return cfail(x, "max", "is required");
        if (!(ob->max > ob->min)) return cfail(x, "max", "must be more than min");
    }
    if (f[F_BANDS]) {
        struct json_object *a = get(o, "bands");
        if (a) {
            if (!json_object_is_type(a, json_type_array)) return cfail(x, "bands", "must be a list");
            size_t n = json_object_array_length(a);
            if (n > SCR_MAX_BANDS) return cfail(x, "bands", "at most %d", SCR_MAX_BANDS);
            char base[64];
            snprintf(base, sizeof(base), "%s", x->path);
            for (size_t i = 0; i < n; i++) {
                struct json_object *e = json_object_array_get_idx(a, i);
                scr_band_t *b = &ob->bands[i];
                snprintf(x->path, sizeof(x->path), "%.40sbands[%zu].", base, i);   /* base is at most "pages[127].objects[63]." */
                if (!json_object_is_type(e, json_type_object)) return cfail(x, "", "must be an object");
                int r = get_num(x, e, "from", &b->from);
                if (r < 0) return -1;
                if (!r) return cfail(x, "from", "is required");
                r = get_num(x, e, "to", &b->to);
                if (r < 0) return -1;
                if (!r) return cfail(x, "to", "is required");
                r = get_color(x, e, "color", &b->color);
                if (r < 0) return -1;
                if (!r) return cfail(x, "color", "is required");
                if (!(b->to > b->from)) return cfail(x, "to", "must be more than from");
                if (b->from < ob->min || b->to > ob->max) return cfail(x, "", "must lie between the gauge's min and max");
            }
            snprintf(x->path, sizeof(x->path), "%s", base);
            ob->n_bands = (uint8_t)n;
        }
    }
    if (f[F_MINUTES]) {
        int r = get_int(x, o, "minutes", 1, SCR_TREND_MINUTES, &v);
        if (r < 0) return -1;
        if (r) ob->minutes = (uint8_t)v;
    }
    if (f[F_PICTURE]) {
        if (get_str(x, o, "picture", ob->picture, sizeof(ob->picture), true) < 0) return -1;
        if (!scr_picture_name_ok(ob->picture)) return cfail(x, "picture", "use a-z, 0-9, _ and -");
    }
    if (f[F_ACTION]) {
        char a[16];
        if (get_str(x, o, "action", a, sizeof(a), true) < 0) return -1;
        if (!strcmp(a, "set")) ob->action = SCR_ACT_SET;
        else if (!strcmp(a, "toggle")) ob->action = SCR_ACT_TOGGLE;
        else return cfail(x, "action", "must be set or toggle");
        if (ob->action == SCR_ACT_SET) {
            int r = get_num(x, o, "value", &ob->value);
            if (r < 0) return -1;
            if (!r) return cfail(x, "value", "is required for action set");
        }
    }
    return 0;
}

/* ---- the document --------------------------------------------------------------- */

void scr_init(scr_config_t *c)
{
    memset(c, 0, sizeof(*c));
}

void scr_free(scr_config_t *c)
{
    free(c->objects);
    scr_init(c);
}

int scr_parse(struct json_object *doc, scr_config_t *c, char *err, size_t en)
{
    ctx_t x = { .err = err, .en = en };
    if (err && en) err[0] = '\0';
    scr_free(c);
    if (!doc || !json_object_is_type(doc, json_type_object)) return fail(err, en, "document", "must be a JSON object");

    long long ver;
    int r = get_int(&x, doc, "version", 0, 1000, &ver);
    if (r < 0) return -1;
    if (r && ver != SCR_VERSION) return fail(err, en, "version", "must be %d", SCR_VERSION);

    struct json_object *pages = get(doc, "pages");
    if (!pages) return 0;
    if (!json_object_is_type(pages, json_type_array)) return fail(err, en, "pages", "must be a list");
    size_t np = json_object_array_length(pages);
    if (np > SCR_MAX_PAGES) return fail(err, en, "pages", "at most %d pages", SCR_MAX_PAGES);

    /* Count first, so one allocation holds every object. */
    size_t total = 0;
    for (size_t i = 0; i < np; i++) {
        struct json_object *p = json_object_array_get_idx(pages, i), *objs;
        char f[32];
        snprintf(f, sizeof(f), "pages[%zu]", i);
        if (!json_object_is_type(p, json_type_object)) return fail(err, en, f, "must be an object");
        objs = get(p, "objects");
        if (!objs) continue;
        snprintf(f, sizeof(f), "pages[%zu].objects", i);
        if (!json_object_is_type(objs, json_type_array)) return fail(err, en, f, "must be a list");
        size_t n = json_object_array_length(objs);
        if (n > SCR_MAX_OBJECTS) return fail(err, en, f, "at most %d objects on a page", SCR_MAX_OBJECTS);
        total += n;
    }
    if (total) {
        c->objects = calloc(total, sizeof(*c->objects));
        if (!c->objects) return fail(err, en, "document", "out of memory");
    }

    for (size_t i = 0; i < np; i++) {
        struct json_object *p = json_object_array_get_idx(pages, i), *objs = get(p, "objects");
        scr_page_t *pg = &c->pages[i];
        snprintf(x.path, sizeof(x.path), "pages[%zu].", i);
        if (get_str(&x, p, "name", pg->name, sizeof(pg->name), true) < 0) goto bad;
        pg->first = c->n_objects;
        size_t n = objs ? json_object_array_length(objs) : 0;
        for (size_t k = 0; k < n; k++) {
            snprintf(x.path, sizeof(x.path), "pages[%zu].objects[%zu].", i, k);
            if (parse_object(&x, json_object_array_get_idx(objs, k), &c->objects[c->n_objects]) < 0) goto bad;
            c->n_objects++;
            pg->count++;
        }
        c->n_pages++;
    }
    return 0;
bad:
    scr_free(c);
    return -1;
}

int scr_load(const char *path, scr_config_t *c, char *err, size_t en)
{
    scr_free(c);
    if (err && en) err[0] = '\0';
    FILE *fp = fopen(path, "r");
    if (!fp) return errno == ENOENT ? 0 : fail(err, en, path, "%s", strerror(errno));
    char *buf = malloc(SCR_MAX_FILE + 1);
    size_t n = buf ? fread(buf, 1, SCR_MAX_FILE, fp) : 0;
    bool too_big = buf && n == SCR_MAX_FILE && fgetc(fp) != EOF;
    fclose(fp);
    if (!buf) return fail(err, en, path, "out of memory");
    buf[n] = '\0';
    struct json_object *doc = too_big ? NULL : json_tokener_parse(buf);
    free(buf);
    if (!doc && too_big) return fail(err, en, path, "larger than %d MB", SCR_MAX_FILE >> 20);
    if (!doc) return fail(err, en, path, "not valid JSON");
    char why[256];
    int rc = scr_parse(doc, c, why, sizeof(why));
    json_object_put(doc);
    return rc ? fail(err, en, path, "%s", why) : 0;
}

/* ---- back to JSON ------------------------------------------------------------ */

static void add_str(struct json_object *o, const char *k, const char *v) { json_object_object_add(o, k, json_object_new_string(v)); }
static void add_int(struct json_object *o, const char *k, int v) { json_object_object_add(o, k, json_object_new_int(v)); }
/* Shortest text that reads back as the same number: 0.1, not 0.10000000000000001. */
static void add_num(struct json_object *o, const char *k, double v)
{
    char s[32];
    for (int prec = 6; prec <= 17; prec++) {
        snprintf(s, sizeof(s), "%.*g", prec, v);
        if (strtod(s, NULL) == v) break;
    }
    json_object_object_add(o, k, json_object_new_double_s(v, s));
}
static void add_color(struct json_object *o, const char *k, uint32_t v)
{
    char s[8];
    snprintf(s, sizeof(s), "#%06x", (unsigned)(v & 0xFFFFFFu));
    add_str(o, k, s);
}

static struct json_object *object_json(const scr_object_t *ob)
{
    struct json_object *o = json_object_new_object();
    const uint8_t *f = FIELDS[ob->type];
    add_str(o, "type", TYPE_NAMES[ob->type]);
    add_int(o, "x", ob->x);
    add_int(o, "y", ob->y);
    add_int(o, "w", ob->w);
    add_int(o, "h", ob->h);
    if (f[F_TEXT]) add_str(o, "text", ob->text);
    if (f[F_TAG]) add_str(o, "tag", ob->tags[0]);
    if (f[F_TAGS]) {
        struct json_object *a = json_object_new_array();
        for (int i = 0; i < ob->n_tags; i++) json_object_array_add(a, json_object_new_string(ob->tags[i]));
        json_object_object_add(o, "tags", a);
    }
    if (f[F_LABEL]) add_str(o, "label", ob->label);
    if (f[F_UNIT] && ob->unit[0]) add_str(o, "unit", ob->unit);
    if (f[F_DEC] && ob->decimals >= 0) add_int(o, "decimals", ob->decimals);
    if (f[F_SIZE]) add_int(o, "size", ob->size);
    if (f[F_COLOR] && ob->has_color) add_color(o, "color", ob->color);
    if (f[F_LAMP]) {
        add_color(o, "onColor", ob->on_color);
        add_color(o, "offColor", ob->off_color);
        if (ob->has_limit) add_num(o, "limit", ob->limit);
    }
    if (f[F_RANGE]) {
        add_num(o, "min", ob->min);
        add_num(o, "max", ob->max);
    }
    if (f[F_BANDS] && ob->n_bands) {
        struct json_object *a = json_object_new_array();
        for (int i = 0; i < ob->n_bands; i++) {
            struct json_object *b = json_object_new_object();
            add_num(b, "from", ob->bands[i].from);
            add_num(b, "to", ob->bands[i].to);
            add_color(b, "color", ob->bands[i].color);
            json_object_array_add(a, b);
        }
        json_object_object_add(o, "bands", a);
    }
    if (f[F_MINUTES]) add_int(o, "minutes", ob->minutes);
    if (f[F_PICTURE]) add_str(o, "picture", ob->picture);
    if (f[F_ACTION]) {
        add_str(o, "action", ob->action == SCR_ACT_SET ? "set" : "toggle");
        if (ob->action == SCR_ACT_SET) add_num(o, "value", ob->value);
    }
    return o;
}

struct json_object *scr_to_json(const scr_config_t *c)
{
    struct json_object *doc = json_object_new_object(), *pages = json_object_new_array();
    add_int(doc, "version", SCR_VERSION);
    for (uint32_t i = 0; i < c->n_pages; i++) {
        const scr_page_t *pg = &c->pages[i];
        struct json_object *p = json_object_new_object(), *objs = json_object_new_array();
        add_str(p, "name", pg->name);
        for (uint32_t k = 0; k < pg->count; k++) json_object_array_add(objs, object_json(&c->objects[pg->first + k]));
        json_object_object_add(p, "objects", objs);
        json_object_array_add(pages, p);
    }
    json_object_object_add(doc, "pages", pages);
    return doc;
}

int scr_save(const char *path, const scr_config_t *c, char *err, size_t en)
{
    char tmp[256];
    if (snprintf(tmp, sizeof(tmp), "%s.new", path) >= (int)sizeof(tmp)) return fail(err, en, path, "path too long");
    struct json_object *doc = scr_to_json(c);
    const char *text = json_object_to_json_string_ext(doc, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_NOSLASHESCAPE);
    size_t len = strlen(text), off = 0;
    int e = 0;
    (void)unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) e = errno;
    while (fd >= 0 && off < len) {
        ssize_t w = write(fd, text + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { e = w < 0 ? errno : EIO; break; }
        off += (size_t)w;
    }
    json_object_put(doc);
    if (fd >= 0) {
        if (!e && fchmod(fd, 0644) != 0) e = errno;     /* whatever the umask */
        if (!e && fsync(fd) != 0) e = errno;
        if (close(fd) != 0 && !e) e = errno;
    }
    if (!e && rename(tmp, path) != 0) e = errno;
    if (e) {
        (void)unlink(tmp);
        return fail(err, en, path, "could not write: %s", strerror(e));
    }
    return 0;
}

/* ---- small helpers --------------------------------------------------------------- */

const scr_object_t *scr_page_objects(const scr_config_t *c, uint32_t i, uint32_t *n)
{
    if (i >= c->n_pages) { if (n) *n = 0; return NULL; }
    if (n) *n = c->pages[i].count;
    return c->pages[i].count ? &c->objects[c->pages[i].first] : NULL;
}

bool scr_writes(const scr_object_t *o)
{
    return o->type == SCR_BUTTON || o->type == SCR_INPUT;
}

const char *scr_type_name(scr_type_t t)
{
    return (unsigned)t < SCR_TYPE_COUNT ? TYPE_NAMES[t] : NULL;
}

int scr_picture_check(const void *data, size_t n, uint16_t *w, uint16_t *h, char *err, size_t en)
{
    const uint8_t *b = data;
    if (n < SCR_PIC_HEADER || memcmp(b, SCR_PIC_MAGIC, 4) != 0) return fail(err, en, "picture", "not a picture made by the web page");
    if (n > SCR_PIC_MAX_BYTES) return fail(err, en, "picture", "larger than %d kB", SCR_PIC_MAX_BYTES / 1024);
    uint16_t pw = (uint16_t)(b[4] | b[5] << 8), ph = (uint16_t)(b[6] | b[7] << 8);
    uint32_t fmt = (uint32_t)b[8] | (uint32_t)b[9] << 8 | (uint32_t)b[10] << 16 | (uint32_t)b[11] << 24;
    if (fmt != SCR_PIC_RGB565A8) return fail(err, en, "picture", "unknown format %u", (unsigned)fmt);
    if (pw < 1 || ph < 1 || pw > SCR_CANVAS_W || ph > SCR_CANVAS_H)
        return fail(err, en, "picture", "%ux%u: must be 1x1 to %dx%d", pw, ph, SCR_CANVAS_W, SCR_CANVAS_H);
    if (n != SCR_PIC_HEADER + (size_t)pw * ph * 3) return fail(err, en, "picture", "%zu bytes, %ux%u needs %zu", n, pw, ph, SCR_PIC_HEADER + (size_t)pw * ph * 3);
    if (w) *w = pw;
    if (h) *h = ph;
    return 0;
}

