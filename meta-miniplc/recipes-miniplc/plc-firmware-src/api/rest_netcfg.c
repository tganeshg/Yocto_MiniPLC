/*
 * Network settings (flexidon_net, shared with the display).
 *
 * GET  /api/config/network          { hostname, ethernet: {mode, address, netmask, gateway,
 *                                   dns: []}, wifi: { role: off|client|hotspot, country,
 *                                   client: {ssid, security: open|wpa2, hidden, passwordSet,
 *                                   mode, address, ...}, hotspot: {ssid, passwordSet, channel,
 *                                   address} }, pendingSeconds: n | null, confirmSeconds }
 *                                   Passwords never leave the device.
 * POST /api/config/network          the same shape, any part of it; an empty or missing
 *                                   password keeps the saved one. Checked (400 with a
 *                                   sentence), saved, applied by flexidon-net; undone after
 *                                   FXN_CONFIRM_SEC unless kept: the page could lose the
 *                                   device when its address changes.
 * POST /api/config/network/keep     keep the change
 * POST /api/config/network/undo     back to the settings before it, now
 * GET  /api/config/network/scan     { networks: [{ ssid, signal, security, freq }], error? }
 * GET  /api/config/network/status   { wifi: { present, role, state, ssid, signal, clients },
 *                                   can: [{ name, state }], pendingSeconds }
 */
#include "rest_netcfg.h"
#include "rest_util.h"
#include "flexidon_net.h"

#include <civetweb.h>
#include <json-c/json.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* one change at a time */
static pthread_mutex_t net_lock = PTHREAD_MUTEX_INITIALIZER;

static bool is(struct mg_connection *conn, const char *m)
{
    return !strcmp(mg_get_request_info(conn)->request_method, m);
}

static struct json_object *settings_reply(const fxn_config_t *c)
{
    struct json_object *o = fxn_to_json(c, false);
    long left = fxn_pending_left(fxn_root());
    json_object_object_add(o, "pendingSeconds", left >= 0 ? json_object_new_int64(left) : NULL);
    json_object_object_add(o, "confirmSeconds", json_object_new_int(FXN_CONFIRM_SEC));
    return o;
}

/* flexidon-net ARGS; its output as JSON (NULL if none). */
static struct json_object *cli(const char *args, int *rc)
{
    char cmd[512], buf[16384];
    snprintf(cmd, sizeof(cmd), "%s %s 2>/dev/null", fxn_cli(), args);
    FILE *p = popen(cmd, "r");
    if (!p) { *rc = -1; return NULL; }
    size_t n = fread(buf, 1, sizeof(buf) - 1, p);
    buf[n] = '\0';
    int st = pclose(p);
    *rc = st;
    return n ? json_tokener_parse(buf) : NULL;
}

static int handle_network(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (rest_options(conn)) return 204;
    fxn_config_t cur;
    if (is(conn, "GET")) {
        fxn_load(fxn_root(), &cur);
        rest_reply_json(conn, 200, settings_reply(&cur));
        return 200;
    }
    if (!is(conn, "POST")) { rest_reply_error(conn, 405, "GET or POST"); return 405; }
    struct json_object *body = rest_read_json(conn, 16384);
    if (!body) return 400;
    char err[256];
    fxn_config_t next;
    pthread_mutex_lock(&net_lock);
    fxn_load(fxn_root(), &cur);
    if (fxn_from_json(body, &cur, &next, err, sizeof(err)) != 0) {
        pthread_mutex_unlock(&net_lock);
        json_object_put(body);
        rest_reply_error(conn, 400, err);
        return 400;
    }
    json_object_put(body);
    int rc = -1;
    if (fxn_begin_change(fxn_root()) == 0 && fxn_save(fxn_root(), &next) == 0) {
        char args[64];
        snprintf(args, sizeof(args), "apply --confirm %d", FXN_CONFIRM_SEC);
        struct json_object *o = cli(args, &rc);
        if (o) json_object_put(o);
    }
    pthread_mutex_unlock(&net_lock);
    if (rc != 0) { rest_reply_error(conn, 500, "The settings could not be applied."); return 500; }
    rest_reply_json(conn, 200, settings_reply(&next));
    return 200;
}

static int handle_verb(struct mg_connection *conn, const char *verb)
{
    if (rest_options(conn)) return 204;
    if (!is(conn, "POST")) { rest_reply_error(conn, 405, "POST only"); return 405; }
    int rc;
    pthread_mutex_lock(&net_lock);
    struct json_object *o = cli(verb, &rc);
    pthread_mutex_unlock(&net_lock);
    if (o) json_object_put(o);
    if (rc != 0) { rest_reply_error(conn, 500, "flexidon-net failed"); return 500; }
    fxn_config_t c;
    fxn_load(fxn_root(), &c);
    rest_reply_json(conn, 200, settings_reply(&c));
    return 200;
}

static int handle_keep(struct mg_connection *conn, void *cbdata) { (void)cbdata; return handle_verb(conn, "keep"); }
static int handle_undo(struct mg_connection *conn, void *cbdata) { (void)cbdata; return handle_verb(conn, "undo"); }

static int handle_read(struct mg_connection *conn, const char *verb)
{
    if (rest_options(conn)) return 204;
    if (!is(conn, "GET")) { rest_reply_error(conn, 405, "GET only"); return 405; }
    int rc;
    struct json_object *o = cli(verb, &rc);
    if (!o) { rest_reply_error(conn, 500, "flexidon-net gave no answer"); return 500; }
    rest_reply_json(conn, 200, o);
    return 200;
}

static int handle_scan(struct mg_connection *conn, void *cbdata) { (void)cbdata; return handle_read(conn, "scan"); }
static int handle_status(struct mg_connection *conn, void *cbdata) { (void)cbdata; return handle_read(conn, "status"); }

void rest_netcfg_register(struct mg_context *ctx)
{
    mg_set_request_handler(ctx, "/api/config/network/keep", handle_keep, NULL);
    mg_set_request_handler(ctx, "/api/config/network/undo", handle_undo, NULL);
    mg_set_request_handler(ctx, "/api/config/network/scan", handle_scan, NULL);
    mg_set_request_handler(ctx, "/api/config/network/status", handle_status, NULL);
    mg_set_request_handler(ctx, "/api/config/network", handle_network, NULL);
}
