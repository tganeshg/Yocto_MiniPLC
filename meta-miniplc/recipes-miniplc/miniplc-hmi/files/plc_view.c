/**
 * @file plc_view.c
 * See plc_view.h.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <json-c/json.h>
#include <mdcu_tag.h>

#include "plc_view.h"

/* Good value of a tag. The lookup is kept until the tag table changes. */
enum { T_STATE, T_SCAN, T_SCAN_MAX, T_LATE, T_MISSED, T_MATH, T_DI, T_DO = T_DI + PV_IO, T_COUNT = T_DO + PV_IO };
static const char *const k_id[T_COUNT] = {
    "plc.state", "plc.scan_us", "plc.scan_max_us", "plc.late_max_us", "plc.missed", "plc.math_errors",
    "io.di1", "io.di2", "io.di3", "io.di4", "io.do1", "io.do2", "io.do3", "io.do4",
};

static bool get(int t, uint32_t *out)
{
    static struct { mdcu_tag_ref_t ref; uint32_t gen; bool ok; } c[T_COUNT];
    mdcu_tag_val_t v;
    uint32_t gen = mdcu_tag_generation();
    if (c[t].gen != gen || !c[t].ok) {
        c[t].gen = gen;
        c[t].ok = gen != 0 && mdcu_tag_find(k_id[t], &c[t].ref) == 0;
    }
    if (!c[t].ok) return false;
    if (mdcu_tag_read(&c[t].ref, 0, &v) != 0) { c[t].ok = false; return false; }
    if (v.quality != MDCU_Q_GOOD) return false;
    *out = (uint32_t)v.raw.u;
    return true;
}

static int num(struct json_object *o, const char *key)
{
    struct json_object *v;
    return json_object_object_get_ex(o, key, &v) ? json_object_get_int(v) : 0;
}

/* Names and times of the applied project; read again only when the file changes. */
static void project(plc_view_t *out)
{
    static plc_view_t   p;
    static struct stat  seen;
    static bool         loaded;
    struct stat st;
    if (stat(PLC_APPLIED_FILE, &st) != 0) memset(&st, 0, sizeof(st));
    if (!loaded || st.st_ino != seen.st_ino || st.st_size != seen.st_size ||
        st.st_mtim.tv_sec != seen.st_mtim.tv_sec || st.st_mtim.tv_nsec != seen.st_mtim.tv_nsec) {
        loaded = true;
        seen = st;
        memset(&p, 0, sizeof(p));
        struct json_object *root = st.st_size ? json_object_from_file(PLC_APPLIED_FILE) : NULL, *pr, *list, *v;
        if (root && json_object_object_get_ex(root, "project", &pr)) {
            p.version = (unsigned)num(root, "version");
            if (json_object_object_get_ex(root, "time", &v)) p.applied = json_object_get_int64(v);
            p.cycle_ms = (unsigned)num(pr, "cycleMs");
            if (json_object_object_get_ex(pr, "programs", &list) && json_object_is_type(list, json_type_array))
                for (size_t i = 0; i < json_object_array_length(list); i++) {
                    struct json_object *g = json_object_array_get_idx(list, i);
                    if (json_object_object_get_ex(g, "enabled", &v) && !json_object_get_boolean(v)) continue;
                    if (p.programs++ == 0 && json_object_object_get_ex(g, "name", &v))
                        snprintf(p.program, sizeof(p.program), "%s", json_object_get_string(v));
                }
        }
        if (root) json_object_put(root);
    }
    out->programs = p.programs;
    memcpy(out->program, p.program, sizeof(p.program));
    out->cycle_ms = p.cycle_ms;
    out->version  = p.version;
    out->applied  = p.applied;
}

void pv_get(plc_view_t *out)
{
    uint32_t v = 0;
    memset(out, 0, sizeof(*out));
    out->alive = get(T_STATE, &v);
    out->state = v;
    if (out->alive) {
        out->alive = get(T_SCAN, &out->scan_us) && get(T_SCAN_MAX, &out->scan_max_us) && get(T_LATE, &out->late_max_us) &&
                     get(T_MISSED, &out->missed) && get(T_MATH, &out->math_errors);
    }
    out->io_ok = true;
    for (int i = 0; i < PV_IO; i++) {
        uint32_t a = 0, b = 0;
        if (!get(T_DI + i, &a) || !get(T_DO + i, &b)) out->io_ok = false;
        out->di   |= (uint8_t)((a != 0) << i);
        out->dout |= (uint8_t)((b != 0) << i);
    }
    project(out);
}
