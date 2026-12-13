/*
 * GET /api/system/about --- the device and its software, for the About page (the
 * display's About tab reads the same files through flexidon_about).
 *
 *   { product, version, buildTime, commit, release (false: no /etc/flexidon-release),
 *     kernel, realtime, os, model, serial, mac, hostname,
 *     parts: [{ id, name, version, build, running: true | false | "some" | null,
 *               services: [true, false], differs }], partsDiffer,
 *     license, licenseNote, credits: [{ name, version, license, usedBy }] }
 */
#include "rest_about.h"
#include "rest_util.h"
#include "flexidon_about.h"

#include <civetweb.h>
#include <json-c/json.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STR(s) json_object_new_string(s)
#define OPT(s) ((s)[0] ? json_object_new_string(s) : NULL)

const char *rest_about_version(char *buf, size_t n)
{
    fxa_info_t *a = malloc(sizeof(*a));
    if (!a) return snprintf(buf, n, "unknown"), buf;
    fxa_read(fxa_root(), a);
    snprintf(buf, n, "%s", a->version[0] ? a->version : "unknown");
    free(a);
    return buf;
}

static int handle_about(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (rest_options(conn)) return 204;
    if (strcmp(mg_get_request_info(conn)->request_method, "GET") != 0) {
        rest_reply_error(conn, 405, "GET only");
        return 405;
    }
    fxa_info_t *a = malloc(sizeof(*a));
    if (!a) {
        rest_reply_error(conn, 500, "out of memory");
        return 500;
    }
    fxa_read(fxa_root(), a);

    struct json_object *o = json_object_new_object(), *parts = json_object_new_array(), *cr = json_object_new_array();
    json_object_object_add(o, "product", STR(a->product));
    json_object_object_add(o, "version", OPT(a->version));
    json_object_object_add(o, "release", json_object_new_boolean(a->release));
    json_object_object_add(o, "buildTime", OPT(a->build_time));
    json_object_object_add(o, "commit", OPT(a->commit));
    json_object_object_add(o, "kernel", OPT(a->kernel));
    json_object_object_add(o, "realtime", json_object_new_boolean(a->realtime));
    json_object_object_add(o, "os", OPT(a->os));
    json_object_object_add(o, "model", OPT(a->model));
    json_object_object_add(o, "serial", OPT(a->serial));
    json_object_object_add(o, "mac", OPT(a->mac));
    json_object_object_add(o, "hostname", OPT(a->hostname));
    for (int i = 0; i < a->n_parts; i++) {
        const fxa_part_t *p = &a->parts[i];
        struct json_object *e = json_object_new_object(), *sv = json_object_new_array();
        json_object_object_add(e, "id", STR(p->id));
        json_object_object_add(e, "name", STR(p->name));
        json_object_object_add(e, "version", OPT(p->version));
        json_object_object_add(e, "build", OPT(p->build));
        json_object_object_add(e, "running", p->running == FXA_RUN_NONE ? NULL
                               : p->running == FXA_RUN_SOME ? STR("some") : json_object_new_boolean(p->running == FXA_RUN_YES));
        for (int k = 0; k < p->n_pids; k++) json_object_array_add(sv, json_object_new_boolean(p->pid_running[k]));
        json_object_object_add(e, "services", sv);
        json_object_object_add(e, "differs", json_object_new_boolean(p->differs));
        json_object_array_add(parts, e);
    }
    json_object_object_add(o, "parts", parts);
    json_object_object_add(o, "partsDiffer", json_object_new_int(a->n_differ));
    json_object_object_add(o, "license", STR(FXA_LICENSE));
    json_object_object_add(o, "licenseNote", STR(FXA_LICENSE_NOTE));
    for (int i = 0; i < fxa_n_credits; i++) {
        struct json_object *e = json_object_new_object();
        json_object_object_add(e, "name", STR(fxa_credits[i].name));
        json_object_object_add(e, "version", OPT(fxa_credits[i].version));
        json_object_object_add(e, "license", STR(fxa_credits[i].license));
        json_object_object_add(e, "usedBy", STR(fxa_credits[i].used_by));
        json_object_array_add(cr, e);
    }
    json_object_object_add(o, "credits", cr);
    free(a);
    rest_reply_json(conn, 200, o);
    return 200;
}

void rest_about_register(struct mg_context *ctx)
{
    mg_set_request_handler(ctx, "/api/system/about", handle_about, NULL);
}
