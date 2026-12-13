/*
 * The device and its software, read through flexidon_about (the display reads the same).
 *
 * GET /api/system/about        for customers: { product, tagline, version, releaseDate,
 *                              model, hwRev, serial, ip, mac, manufacturer, supportEmail,
 *                              supportWeb, copyrightYear }
 * GET /api/system/diagnostics  for service: { version, release, buildTime, commit, kernel,
 *                              realtime, os, board, boardSerial, hostname,
 *                              parts: [{ id, name, version, build, running: true | false |
 *                              "some" | null, services: [bool], differs }], partsDiffer }
 * GET /api/system/licenses     { product, sourceOfferEmail, components: [{ name, version,
 *                              license, files: [..] }] } from the image's license manifest
 *                              and texts (scripts/flexidon-licenses.sh)
 * GET /api/system/licenses?name=<component>&file=<file>   that license text, text/plain
 */
#include "rest_about.h"
#include "rest_util.h"
#include "flexidon_about.h"

#include <civetweb.h>
#include <json-c/json.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define STR(s) json_object_new_string(s)
#define OPT(s) ((s)[0] ? json_object_new_string(s) : NULL)
#define LIC_DIR      "/usr/share/flexidon/licenses"
#define LIC_MANIFEST LIC_DIR "/license.manifest"
#define LIC_TEXT_MAX (1024 * 1024)

const char *rest_about_version(char *buf, size_t n)
{
    fxa_info_t *a = malloc(sizeof(*a));
    if (!a) return snprintf(buf, n, "unknown"), buf;
    fxa_read(fxa_root(), a);
    snprintf(buf, n, "%s", a->version[0] ? a->version : "unknown");
    free(a);
    return buf;
}

/* GET only; reads the info. NULL after replying. */
static fxa_info_t *begin(struct mg_connection *conn)
{
    if (strcmp(mg_get_request_info(conn)->request_method, "GET") != 0) {
        rest_reply_error(conn, 405, "GET only");
        return NULL;
    }
    fxa_info_t *a = malloc(sizeof(*a));
    if (!a) {
        rest_reply_error(conn, 500, "out of memory");
        return NULL;
    }
    fxa_read(fxa_root(), a);
    return a;
}

static int handle_about(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (rest_options(conn)) return 204;
    fxa_info_t *a = begin(conn);
    if (!a) return 400;
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "product", STR(a->model_name));
    json_object_object_add(o, "tagline", OPT(a->tagline));
    json_object_object_add(o, "version", OPT(a->version));
    json_object_object_add(o, "releaseDate", OPT(a->release_date));
    json_object_object_add(o, "model", OPT(a->model));
    json_object_object_add(o, "hwRev", OPT(a->hw_rev));
    json_object_object_add(o, "serial", OPT(a->serial));
    json_object_object_add(o, "ip", OPT(a->ip));
    json_object_object_add(o, "mac", OPT(a->mac));
    json_object_object_add(o, "manufacturer", OPT(a->manufacturer));
    json_object_object_add(o, "supportEmail", OPT(a->support_email));
    json_object_object_add(o, "supportWeb", OPT(a->support_web));
    json_object_object_add(o, "copyrightYear", a->release_date[0] ? json_object_new_int(atoi(a->release_date)) : NULL);
    free(a);
    rest_reply_json(conn, 200, o);
    return 200;
}

static int handle_diagnostics(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (rest_options(conn)) return 204;
    fxa_info_t *a = begin(conn);
    if (!a) return 400;
    struct json_object *o = json_object_new_object(), *parts = json_object_new_array();
    json_object_object_add(o, "version", OPT(a->version));
    json_object_object_add(o, "release", json_object_new_boolean(a->release));
    json_object_object_add(o, "buildTime", OPT(a->build_time));
    json_object_object_add(o, "commit", OPT(a->commit));
    json_object_object_add(o, "kernel", OPT(a->kernel));
    json_object_object_add(o, "realtime", json_object_new_boolean(a->realtime));
    json_object_object_add(o, "os", OPT(a->os));
    json_object_object_add(o, "board", OPT(a->board));
    json_object_object_add(o, "boardSerial", OPT(a->board_serial));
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
    free(a);
    rest_reply_json(conn, 200, o);
    return 200;
}

/* A file or folder name from a request: no path, nothing hidden. */
static int plain_name(const char *s)
{
    return s[0] && s[0] != '.' && !strchr(s, '/') && strlen(s) < 128;
}

static void lic_path(char *p, size_t n, const char *rel)
{
    snprintf(p, n, "%s%s", fxa_root(), rel);
}

static int send_text(struct mg_connection *conn, const char *name, const char *file)
{
    char p[512], dir[300];
    lic_path(dir, sizeof(dir), LIC_DIR);
    snprintf(p, sizeof(p), "%s/%s/%s", dir, name, file);
    struct stat st;
    FILE *f = NULL;
    if (!plain_name(name) || !plain_name(file) || !strcmp(file, "recipeinfo") || stat(p, &st) != 0 || !S_ISREG(st.st_mode)
        || st.st_size > LIC_TEXT_MAX || !(f = fopen(p, "r"))) {
        rest_reply_error(conn, 404, "no such license text");
        return 404;
    }
    mg_printf(conn, "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: %lld\r\n"
                    "Cache-Control: max-age=3600\r\nConnection: close\r\n\r\n", (long long)st.st_size);
    char buf[8192];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) mg_write(conn, buf, got);
    fclose(f);
    return 200;
}

/* json_object_array_sort comparators: components by "name", file names as strings */
static int by_name(const void *x, const void *y)
{
    struct json_object *na = NULL, *nb = NULL;
    json_object_object_get_ex(*(struct json_object *const *)x, "name", &na);
    json_object_object_get_ex(*(struct json_object *const *)y, "name", &nb);
    return strcasecmp(json_object_get_string(na) ? json_object_get_string(na) : "",
                      json_object_get_string(nb) ? json_object_get_string(nb) : "");
}

static int by_text(const void *x, const void *y)
{
    return strcmp(json_object_get_string(*(struct json_object *const *)x),
                  json_object_get_string(*(struct json_object *const *)y));
}

/* One component per recipe of the manifest; its version and license from the package
 * of the same name, else the first. */
static struct json_object *components(void)
{
    char p[300], dir[300], line[512], pkg[128] = "", ver[64] = "", rec[128] = "";
    lic_path(p, sizeof(p), LIC_MANIFEST);
    lic_path(dir, sizeof(dir), LIC_DIR);
    struct json_object *byrec = json_object_new_object(), *arr = json_object_new_array();
    FILE *f = fopen(p, "r");
    while (f && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!strncmp(line, "PACKAGE NAME: ", 14)) snprintf(pkg, sizeof(pkg), "%s", line + 14);
        else if (!strncmp(line, "PACKAGE VERSION: ", 17)) snprintf(ver, sizeof(ver), "%s", line + 17);
        else if (!strncmp(line, "RECIPE NAME: ", 13)) snprintf(rec, sizeof(rec), "%s", line + 13);
        else if (!strncmp(line, "LICENSE: ", 9) && rec[0]) {
            struct json_object *e = NULL;
            bool main_pkg = !strcmp(pkg, rec);
            if (!json_object_object_get_ex(byrec, rec, &e)) {
                e = json_object_new_object();
                json_object_object_add(e, "name", STR(rec));
                json_object_object_add(byrec, rec, e);
                json_object_array_add(arr, json_object_get(e));
                main_pkg = true;                              /* first one counts until the main package */
            }
            if (main_pkg) {
                json_object_object_add(e, "version", STR(ver));
                json_object_object_add(e, "license", STR(line + 9));
            }
            pkg[0] = ver[0] = rec[0] = '\0';
        }
    }
    if (f) fclose(f);
    size_t n = json_object_array_length(arr);
    for (size_t i = 0; i < n; i++) {
        struct json_object *e = json_object_array_get_idx(arr, i), *nm, *files = json_object_new_array();
        json_object_object_get_ex(e, "name", &nm);
        char d[600];
        snprintf(d, sizeof(d), "%s/%s", dir, json_object_get_string(nm));
        DIR *dd = opendir(d);
        struct dirent *de;
        while (dd && (de = readdir(dd)))
            if (plain_name(de->d_name) && strcmp(de->d_name, "recipeinfo")) json_object_array_add(files, STR(de->d_name));
        if (dd) closedir(dd);
        json_object_array_sort(files, by_text);
        json_object_object_add(e, "files", files);
    }
    json_object_array_sort(arr, by_name);
    json_object_put(byrec);
    return arr;
}

static int handle_licenses(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (rest_options(conn)) return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    char name[160] = "", file[160] = "";
    if (ri->query_string && mg_get_var(ri->query_string, strlen(ri->query_string), "name", name, sizeof(name)) > 0) {
        mg_get_var(ri->query_string, strlen(ri->query_string), "file", file, sizeof(file));
        return send_text(conn, name, file);
    }
    fxa_info_t *a = begin(conn);
    if (!a) return 400;
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "product", STR(a->model_name));
    json_object_object_add(o, "sourceOfferEmail", OPT(a->source_email));
    json_object_object_add(o, "components", components());
    free(a);
    rest_reply_json(conn, 200, o);
    return 200;
}

void rest_about_register(struct mg_context *ctx)
{
    mg_set_request_handler(ctx, "/api/system/about", handle_about, NULL);
    mg_set_request_handler(ctx, "/api/system/diagnostics", handle_diagnostics, NULL);
    mg_set_request_handler(ctx, "/api/system/licenses", handle_licenses, NULL);
}
