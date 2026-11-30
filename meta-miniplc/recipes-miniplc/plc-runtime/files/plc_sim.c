#define _GNU_SOURCE
#include "plc_sim.h"
#include "plc_exec.h"

#include <ctype.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define MAX_TESTS 200
#define MAX_TEST_SCANS 2000000     /* all steps of one test */

typedef struct {
    plc_exec_t x;
    struct json_object *report;
    int64_t    now;
    uint32_t   cycle_ms;
    plc_cell_t in[PLC_MAX_BINDS];  /* what the "devices" deliver */
    bool       good[PLC_MAX_BINDS];
    plc_fault_t fault;
} sim_t;

static const char *jstr(struct json_object *o, const char *k, const char *d)
{
    struct json_object *j = NULL;
    return o && json_object_object_get_ex(o, k, &j) && json_object_is_type(j, json_type_string) ? json_object_get_string(j) : d;
}

static int sim_init(sim_t *s, plc_result_t *r)
{
    char err[128];
    plc_image_t im;
    memset(s, 0, sizeof(*s));
    s->report = r->report;
    if (!r->image || plc_image_load(r->image, r->image_len, &im, err, sizeof(err)) != 0) return -1;
    if (plc_exec_init(&s->x, &im) != 0) return -1;
    s->cycle_ms = s->x.img.hdr.cycle_us / 1000;
    for (uint32_t i = 0; i < PLC_MAX_BINDS; i++) s->good[i] = true;
    return 0;
}

static void sim_restart(sim_t *s)
{
    memcpy(s->x.cell, s->x.img.init, s->x.img.hdr.n_cells * sizeof(plc_cell_t));
    s->x.scans = 0;
    s->x.math_errors = 0;
    s->now = 0;
    s->fault = PLC_FAULT_NONE;
    memset(s->in, 0, sizeof(s->in));
    for (uint32_t i = 0; i < PLC_MAX_BINDS; i++) s->good[i] = true;
}

static void sim_scan(sim_t *s)
{
    if (s->fault) return;
    for (uint32_t i = 0; i < s->x.img.hdr.n_binds; i++) {
        const plc_bind_t *b = &s->x.img.binds[i];
        if (b->kind == PLC_B_DI || b->kind == PLC_B_REG_IN) s->x.cell[b->cell] = s->in[i];
        else if (b->kind == PLC_B_TAG_IN) plc_exec_input(&s->x, b, s->in[i], s->good[i]);
    }
    s->fault = plc_exec_scan(&s->x, s->now);
    s->now += s->cycle_ms;
}

/* A name as the user writes it. Returns 0 and where it is. */
typedef struct { uint16_t cell; int type; int bind; bool is_ok, input; } where_t;

static int find(sim_t *s, const char *id, where_t *w)
{
    const plc_image_t *im = &s->x.img;
    memset(w, 0, sizeof(*w));
    w->bind = -1;
    for (uint32_t i = 0; i < im->hdr.n_binds; i++) {
        const plc_bind_t *b = &im->binds[i];
        char name[PLC_ID_LEN + 8];
        if (b->kind == PLC_B_DI) snprintf(name, sizeof(name), "io.di%u", b->addr + 1);
        else if (b->kind == PLC_B_DO) snprintf(name, sizeof(name), "io.do%u", b->addr + 1);
        else if (b->kind == PLC_B_REG_IN || b->kind == PLC_B_REG_OUT) {
            snprintf(name, sizeof(name), "%%R%u:%s", b->addr, plc_type_name((plc_type_t)b->type));
            if (b->type == PLC_T_UINT && !strchr(id, ':')) name[strcspn(name, ":")] = '\0';
        } else snprintf(name, sizeof(name), "%s", b->id);
        size_t n = strlen(name);
        bool ok = b->kind == PLC_B_TAG_IN && !strncasecmp(id, name, n) && !strcasecmp(id + n, ".ok");
        if (!ok && strcasecmp(id, name)) continue;
        w->bind = (int)i;
        w->is_ok = ok;
        w->cell = ok ? b->ok_cell : b->cell;
        w->type = ok ? PLC_T_BOOL : b->type;
        w->input = b->kind == PLC_B_DI || b->kind == PLC_B_TAG_IN || b->kind == PLC_B_REG_IN;
        return 0;
    }
    /* Program.var, Program.arr[2], Program.t1.Q, plc.x */
    struct json_object *syms = NULL;
    char base[PLC_ID_LEN * 2];
    snprintf(base, sizeof(base), "%s", id);
    int idx = -1;
    char *br = strchr(base, '[');
    if (br) { idx = atoi(br + 1); *br = '\0'; }
    if (!json_object_object_get_ex(s->report, "symbols", &syms)) return -1;
    for (size_t i = 0; i < json_object_array_length(syms); i++) {
        struct json_object *y = json_object_array_get_idx(syms, i), *j;
        const char *name = jstr(y, "name", ""), *type = jstr(y, "type", ""), *mem = jstr(y, "members", NULL);
        size_t n = strlen(name);
        json_object_object_get_ex(y, "cell", &j);
        int cell = json_object_get_int(j);
        if (!strcasecmp(base, name) && !mem) {
            int count = 0, lo = 0;
            if (json_object_object_get_ex(y, "count", &j)) count = json_object_get_int(j);
            if (json_object_object_get_ex(y, "lo", &j)) lo = json_object_get_int(j);
            if (count) { if (!br || idx < lo || idx >= lo + count) return -1; cell += idx - lo; }
            for (int t = 0; t < PLC_T_COUNT; t++) if (!strcmp(type, plc_type_name((plc_type_t)t))) w->type = t;
            w->cell = (uint16_t)cell;
            return 0;
        }
        if (mem && !strncasecmp(base, name, n) && base[n] == '.') {
            char list[128], *sv = NULL;
            snprintf(list, sizeof(list), "%s", mem);
            int k = 0;
            for (char *m = strtok_r(list, " ", &sv); m; m = strtok_r(NULL, " ", &sv), k++) {
                char *c = strchr(m, ':');
                *c = '\0';
                if (strcasecmp(m, base + n + 1)) continue;
                for (int t = 0; t < PLC_T_COUNT; t++) if (!strcmp(c + 1, plc_type_name((plc_type_t)t))) w->type = t;
                w->cell = (uint16_t)(cell + k);
                return 0;
            }
        }
    }
    return -1;
}

static int to_cell(struct json_object *v, int type, plc_cell_t *c)
{
    bool num = json_object_is_type(v, json_type_int) || json_object_is_type(v, json_type_double) ||
               json_object_is_type(v, json_type_boolean);
    if (!num) return -1;
    if (plc_type_is_float((plc_type_t)type)) {
        c->f = json_object_get_double(v);
        if (!isfinite(c->f)) return -1;
        if (type == PLC_T_REAL) c->f = (double)(float)c->f;
        return 0;
    }
    c->i = json_object_get_int64(v);
    switch (type) {
    case PLC_T_BOOL:  c->i = c->i != 0; break;
    case PLC_T_INT:   c->i = (int16_t)c->i; break;
    case PLC_T_UINT:  c->i = (uint16_t)c->i; break;
    case PLC_T_DINT:  c->i = (int32_t)c->i; break;
    case PLC_T_UDINT: c->i = (uint32_t)c->i; break;
    default: break;
    }
    return 0;
}

static struct json_object *cell_json(plc_cell_t c, int type)
{
    if (type == PLC_T_BOOL) return json_object_new_boolean(c.i != 0);
    if (plc_type_is_float((plc_type_t)type)) return isfinite(c.f) ? json_object_new_double(c.f) : NULL;
    return json_object_new_int64(c.i);
}

static int sim_set(sim_t *s, const char *id, struct json_object *v, char *err, size_t en)
{
    where_t w;
    plc_cell_t c;
    if (find(s, id, &w) != 0) { snprintf(err, en, "\"%s\" is not used by the programs", id); return -1; }
    if (to_cell(v, w.type, &c) != 0) { snprintf(err, en, "%s: wrong value", id); return -1; }
    if (w.is_ok) { s->good[w.bind] = c.i != 0; return 0; }
    if (w.input) { s->in[w.bind] = c; if (s->x.img.binds[w.bind].kind == PLC_B_TAG_IN) s->good[w.bind] = true; return 0; }
    s->x.cell[w.cell] = c;
    return 0;
}

/* ===== tests =========================================================== */

static bool expect_ok(plc_cell_t c, int type, struct json_object *want, char *got, size_t gn)
{
    double x = plc_type_is_float((plc_type_t)type) ? c.f : (double)c.i;
    snprintf(got, gn, "%.10g", x);
    if (json_object_is_type(want, json_type_object)) {
        struct json_object *j;
        if (json_object_object_get_ex(want, "min", &j) && x < json_object_get_double(j)) return false;
        if (json_object_object_get_ex(want, "max", &j) && x > json_object_get_double(j)) return false;
        return true;
    }
    if (!plc_type_is_float((plc_type_t)type)) return c.i == json_object_get_int64(want);
    double w = json_object_get_double(want);
    return fabs(x - w) <= fabs(w) * 1e-6 + 1e-9;
}

static struct json_object *run_test(sim_t *s, struct json_object *t)
{
    struct json_object *res = json_object_new_object(), *steps = NULL;
    char msg[200] = "";
    int at = 0;
    int64_t scans = 0;
    sim_restart(s);
    json_object_object_get_ex(t, "steps", &steps);
    size_t n = steps && json_object_is_type(steps, json_type_array) ? json_object_array_length(steps) : 0;
    if (n == 0) snprintf(msg, sizeof(msg), "the test has no steps");
    for (size_t i = 0; i < n && !msg[0]; i++) {
        struct json_object *st = json_object_array_get_idx(steps, i), *j = NULL;
        at = (int)i + 1;
        if (!json_object_is_type(st, json_type_object)) { snprintf(msg, sizeof(msg), "not a step"); break; }
        if (json_object_object_get_ex(st, "set", &j) && json_object_is_type(j, json_type_object)) {
            json_object_object_foreach(j, id, v)
                if (sim_set(s, id, v, msg, sizeof(msg)) != 0) break;
        }
        int64_t k = 1;
        if (json_object_object_get_ex(st, "scans", &j)) k = json_object_get_int64(j);
        else if (json_object_object_get_ex(st, "ms", &j)) k = (json_object_get_int64(j) + s->cycle_ms - 1) / s->cycle_ms;
        if (k < 0 || (scans += k) > MAX_TEST_SCANS) { snprintf(msg, sizeof(msg), "too many scans"); break; }
        for (; k > 0 && !msg[0] && !s->fault; k--) sim_scan(s);
        if (s->fault && !msg[0]) snprintf(msg, sizeof(msg), "fault: %s", plc_fault_name(s->fault));
        if (!msg[0] && json_object_object_get_ex(st, "expect", &j) && json_object_is_type(j, json_type_object)) {
            json_object_object_foreach(j, id, v) {
                where_t w;
                char got[40];
                if (find(s, id, &w) != 0 || (w.is_ok && w.cell == PLC_NO_CELL)) {
                    snprintf(msg, sizeof(msg), "\"%s\" is not used by the programs", id);
                    break;
                }
                if (!expect_ok(s->x.cell[w.cell], w.type, v, got, sizeof(got))) {
                    snprintf(msg, sizeof(msg), "%s is %s, expected %s", id, got, json_object_to_json_string(v));
                    break;
                }
            }
        }
    }
    json_object_object_add(res, "name", json_object_new_string(jstr(t, "name", "")));
    json_object_object_add(res, "ok", json_object_new_boolean(!msg[0]));
    if (msg[0]) {
        json_object_object_add(res, "step", json_object_new_int(at));
        json_object_object_add(res, "msg", json_object_new_string(msg));
    }
    return res;
}

void plc_run_tests(struct json_object *project, plc_result_t *r)
{
    struct json_object *tests = NULL, *out = json_object_new_array();
    sim_t *s = calloc(1, sizeof(*s));
    bool ok = true;
    if (json_object_object_get_ex(project, "tests", &tests) && json_object_is_type(tests, json_type_array) && s &&
        sim_init(s, r) == 0) {
        size_t n = json_object_array_length(tests);
        for (size_t i = 0; i < n && i < MAX_TESTS; i++) {
            struct json_object *res = run_test(s, json_object_array_get_idx(tests, i)), *j;
            if (json_object_object_get_ex(res, "ok", &j) && !json_object_get_boolean(j)) ok = false;
            json_object_array_add(out, res);
        }
        plc_exec_free(&s->x);
    }
    free(s);
    json_object_object_add(r->report, "tests", out);
    json_object_object_add(r->report, "testsOk", json_object_new_boolean(ok));
}

/* ===== interactive ===================================================== */

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void reply(sim_t *s, bool running, struct json_object *cmd, const char *err)
{
    struct json_object *o = json_object_new_object(), *j = NULL;
    json_object_object_add(o, "running", json_object_new_boolean(running));
    json_object_object_add(o, "scans", json_object_new_int64((int64_t)s->x.scans));
    json_object_object_add(o, "ms", json_object_new_int64(s->now));
    json_object_object_add(o, "mathErrors", json_object_new_int64(s->x.math_errors));
    if (s->fault) {
        const plc_line_t *l = &s->x.img.lines[s->x.fault_pc];
        json_object_object_add(o, "fault", json_object_new_string(plc_fault_name(s->fault)));
        json_object_object_add(o, "faultProg", json_object_new_string(s->x.img.hdr.n_progs ? s->x.img.progs[l->prog].name : ""));
        json_object_object_add(o, "faultLine", json_object_new_int(l->line));
    }
    if (err) json_object_object_add(o, "error", json_object_new_string(err));
    static const char *const lists[] = { "i", "f" };
    for (int k = 0; cmd && k < 2; k++) {
        if (!json_object_object_get_ex(cmd, lists[k], &j) || !json_object_is_type(j, json_type_array)) continue;
        struct json_object *a = json_object_new_array();
        for (size_t i = 0; i < json_object_array_length(j); i++) {
            int c = json_object_get_int(json_object_array_get_idx(j, i));
            json_object_array_add(a, c < 0 || (uint32_t)c >= s->x.img.hdr.n_cells ? NULL
                                     : cell_json(s->x.cell[c], k ? PLC_T_LREAL : PLC_T_LINT));
        }
        json_object_object_add(o, lists[k], a);
    }
    /* inputs as they are set, for the I/O panel */
    struct json_object *in = json_object_new_object();
    for (uint32_t i = 0; i < s->x.img.hdr.n_binds; i++) {
        const plc_bind_t *b = &s->x.img.binds[i];
        char name[PLC_ID_LEN + 8];
        if (b->kind == PLC_B_DI) snprintf(name, sizeof(name), "io.di%u", b->addr + 1);
        else if (b->kind == PLC_B_TAG_IN) snprintf(name, sizeof(name), "%s", b->id);
        else if (b->kind == PLC_B_REG_IN) snprintf(name, sizeof(name), "%%R%u:%s", b->addr, plc_type_name((plc_type_t)b->type));
        else continue;
        struct json_object *e = json_object_new_object();
        json_object_object_add(e, "v", cell_json(s->in[i], b->type));
        json_object_object_add(e, "ok", json_object_new_boolean(s->good[i]));
        json_object_object_add(in, name, e);
    }
    json_object_object_add(o, "inputs", in);
    printf("%s\n", json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
    fflush(stdout);
    json_object_put(o);
}

int plc_simulate(plc_result_t *r)
{
    sim_t *s = calloc(1, sizeof(*s));
    bool running = false;
    int64_t due = 0;
    char *line = malloc(256 * 1024);
    size_t have = 0, cap = 256 * 1024;
    if (!s || !line || sim_init(s, r) != 0) return 1;

    for (;;) {
        int wait = -1;
        if (running) {
            int64_t t = mono_ms();
            for (int k = 0; t >= due && k < 50; k++) { sim_scan(s); due += s->cycle_ms; }
            if (t - due > 1000) due = t;          /* cannot keep up: run slower, no backlog */
            if (s->fault) running = false;
            t = due - mono_ms();
            wait = t < 1 ? 1 : (int)t;
        }
        struct pollfd p = { .fd = 0, .events = POLLIN };
        if (poll(&p, 1, running ? wait : -1) <= 0) continue;
        ssize_t n = read(0, line + have, cap - have - 1);
        if (n <= 0) break;
        have += (size_t)n;
        char *nl;
        while ((nl = memchr(line, '\n', have)) != NULL) {
            *nl = '\0';
            struct json_object *c = json_tokener_parse(line), *j = NULL;
            const char *cmd = jstr(c, "cmd", "");
            char err[160] = "";
            if (!strcmp(cmd, "run")) { if (!running) due = mono_ms(); running = !s->fault; }
            else if (!strcmp(cmd, "pause")) running = false;
            else if (!strcmp(cmd, "restart")) { sim_restart(s); running = false; }
            else if (!strcmp(cmd, "step")) {
                int k = json_object_object_get_ex(c, "scans", &j) ? json_object_get_int(j) : 1;
                running = false;
                for (k = k < 1 ? 1 : k > 100000 ? 100000 : k; k > 0; k--) sim_scan(s);
            }
            if (json_object_object_get_ex(c, "set", &j) && json_object_is_type(j, json_type_object)) {
                json_object_object_foreach(j, id, v) {
                    char e1[160];
                    if (sim_set(s, id, v, e1, sizeof(e1)) != 0) snprintf(err, sizeof(err), "%s", e1);
                }
            }
            reply(s, running, c, err[0] ? err : NULL);
            if (c) json_object_put(c);
            size_t used = (size_t)(nl + 1 - line);
            memmove(line, nl + 1, have - used);
            have -= used;
        }
        if (have >= cap - 1) have = 0;
    }
    plc_exec_free(&s->x);
    free(s);
    free(line);
    return 0;
}
