/*
 * Tag REST API. The tag table itself is read from the register pool, so what is
 * served here is what every other process sees.
 *
 *   GET  /api/tags                   descriptors
 *   GET  /api/tags/values?prefix=    live values with quality, reason and time
 *   GET  /api/config/tags            user edits
 *   POST /api/config/tags            { "tags": { "<id>": { field: value | null } | null } }
 *
 * Design: meta-miniplc/Docs/design/01-tag-model.md
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "rest_tags.h"
#include "rest_util.h"
#include "../core/tag_registry.h"

#include <civetweb.h>
#include <json-c/json.h>
#include <mdcu_pool.h>
#include <mdcu_tag.h>

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static void add_str(struct json_object *o, const char *k, const char *v)
{
    json_object_object_add(o, k, json_object_new_string(v));
}
static void add_int(struct json_object *o, const char *k, int64_t v)
{
    json_object_object_add(o, k, json_object_new_int64(v));
}

/* Shortest text that is still right: 1229.567, not 1229.5670000000001. */
static struct json_object *num(double v, int digits)
{
    char b[32];
    if (!isfinite(v)) return NULL;
    snprintf(b, sizeof(b), "%.*g", digits, v);
    return json_object_new_double_s(v, b);
}

static struct json_object *raw_json(const mdcu_tag_val_t *v)
{
    char b[24];
    switch (v->type) {
    case MDCU_TT_BOOL: return json_object_new_boolean(v->raw.u != 0);
    case MDCU_TT_U16: case MDCU_TT_U32: return json_object_new_int64((int64_t)v->raw.u);
    case MDCU_TT_I16: case MDCU_TT_I32: return json_object_new_int64(v->raw.i);
    /* Text: JavaScript numbers lose digits above 2^53. */
    case MDCU_TT_U64: snprintf(b, sizeof(b), "%llu", (unsigned long long)v->raw.u); return json_object_new_string(b);
    case MDCU_TT_I64: snprintf(b, sizeof(b), "%lld", (long long)v->raw.i); return json_object_new_string(b);
    case MDCU_TT_F32: return num(v->raw.f, 9);
    case MDCU_TT_F64: return num(v->raw.f, 17);
    case MDCU_TT_STR: return json_object_new_string(v->str);
    }
    return NULL;
}

static struct json_object *value_json(const mdcu_tag_val_t *v)
{
    if (v->type == MDCU_TT_BOOL || v->type == MDCU_TT_STR) return raw_json(v);
    if ((v->type == MDCU_TT_F32 || v->type == MDCU_TT_F64) && !isfinite(v->raw.f)) return NULL;
    return num(v->value, v->type == MDCU_TT_F32 ? 7 : 12);     /* what a float holds */
}

/* Device strings can hold any byte; JSON must stay valid text. */
static void clean_text(char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || (unsigned char)*s > 0x7E) *s = '?';
}

static int get_only(struct mg_connection *conn)
{
    if (!strcmp(mg_get_request_info(conn)->request_method, "GET")) return 1;
    rest_reply_error(conn, 405, "method not allowed");
    return 0;
}
static int pool_ready(struct mg_connection *conn)
{
    if (mdcu_pool_is_open()) return 1;
    rest_reply_error(conn, 503, "register pool unavailable");
    return 0;
}

static int tags_list(struct mg_connection *conn)
{
    struct json_object *edits = tag_registry_edits();
    struct json_object *o = json_object_new_object(), *arr = json_object_new_array();
    add_int(o, "generation", mdcu_tag_generation());

    uint32_t n = mdcu_tag_count();
    for (uint32_t i = 0; i < n; i++) {
        mdcu_tag_ref_t r;
        mdcu_tag_desc_t d;
        if (mdcu_tag_at(i, &r) != 0 || mdcu_tag_desc(&r, &d) != 0) continue;
        char text[TAG_DESCRIPTION_LEN];
        tag_registry_description(d.id, text, sizeof(text));

        struct json_object *t = json_object_new_object();
        add_str(t, "id", d.id);
        add_str(t, "label", d.label);
        add_str(t, "type", mdcu_tag_type_name((mdcu_tag_type_t)d.type));
        add_int(t, "count", d.count);
        add_int(t, "address", d.address);
        add_int(t, "registers", mdcu_tag_words(&d));
        json_object_object_add(t, "scale", num(d.scale, 12));
        json_object_object_add(t, "offset", num(d.offset, 12));
        add_str(t, "unit", d.unit);
        add_str(t, "access", d.access == MDCU_ACC_RW ? "rw" : "r");
        add_int(t, "staleMs", d.stale_ms);
        add_str(t, "source", d.source);
        add_str(t, "description", text);

        /* Fields that differ from the reading's own settings. */
        struct json_object *ed = NULL, *list = json_object_new_array();
        if (json_object_object_get_ex(edits, d.id, &ed) && json_object_is_type(ed, json_type_object)) {
            json_object_object_foreach(ed, key, v) {
                (void)v;
                json_object_array_add(list, json_object_new_string(key));
            }
        }
        json_object_object_add(t, "edited", list);
        json_object_array_add(arr, t);
    }
    json_object_put(edits);
    json_object_object_add(o, "tags", arr);
    rest_reply_json(conn, 200, o);
    return 200;
}

static int tags_values(struct mg_connection *conn)
{
    char prefix[MDCU_TAG_ID_LEN] = "";
    const char *qs = mg_get_request_info(conn)->query_string;
    if (qs) {
        int rc = mg_get_var(qs, strlen(qs), "prefix", prefix, sizeof(prefix));
        if (rc == -2) { rest_reply_error(conn, 400, "prefix too long"); return 400; }
        if (rc < 0) prefix[0] = '\0';
    }

    struct json_object *o = json_object_new_object(), *arr = json_object_new_array();
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    int64_t now_ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
    add_int(o, "generation", mdcu_tag_generation());
    add_int(o, "time", now_ms);

    uint32_t n = mdcu_tag_count();
    for (uint32_t i = 0; i < n; i++) {
        mdcu_tag_ref_t r;
        mdcu_tag_desc_t d;
        mdcu_tag_val_t v;
        if (mdcu_tag_at(i, &r) != 0 || mdcu_tag_desc(&r, &d) != 0) continue;
        if (strncmp(d.id, prefix, strlen(prefix)) != 0) continue;
        if (mdcu_tag_read(&r, 0, &v) != 0) continue;       /* just republished */

        struct json_object *t = json_object_new_object();
        add_str(t, "id", d.id);
        /* No value was ever complete: whatever is in the registers means nothing. */
        struct json_object *val = NULL, *raw = NULL;
        if (v.age_ms != MDCU_TAG_NEVER) {
            clean_text(v.str);
            if (d.count == 1) {
                val = value_json(&v);
                raw = raw_json(&v);
            } else {
                val = json_object_new_array();
                raw = json_object_new_array();
                for (uint16_t k = 0; k < d.count; k++) {
                    mdcu_tag_val_t e;
                    if (mdcu_tag_read(&r, k, &e) != 0) break;
                    json_object_array_add(val, value_json(&e));
                    json_object_array_add(raw, raw_json(&e));
                }
            }
        }
        json_object_object_add(t, "value", val);
        json_object_object_add(t, "raw", raw);
        add_str(t, "quality", mdcu_quality_name(v.quality));
        add_int(t, "code", mdcu_quality_code(v.quality));
        add_str(t, "reason", mdcu_reason_name(v.reason));
        /* Worked out from the age, so it is right even if the clock was set since. */
        if (v.age_ms != MDCU_TAG_NEVER) {
            add_int(t, "ageMs", v.age_ms);
            add_int(t, "time", now_ms - (int64_t)v.age_ms);
        } else {
            json_object_object_add(t, "ageMs", NULL);
            json_object_object_add(t, "time", NULL);
        }
        add_int(t, "errors", v.errors);
        json_object_array_add(arr, t);
    }
    json_object_object_add(o, "tags", arr);
    rest_reply_json(conn, 200, o);
    return 200;
}

static int handle_tags(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (rest_options(conn)) return 204;
    const char *uri = mg_get_request_info(conn)->local_uri;
    int list = !strcmp(uri, "/api/tags"), values = !strcmp(uri, "/api/tags/values");
    if (!list && !values) { rest_reply_error(conn, 404, "not found"); return 404; }
    if (!get_only(conn)) return 405;
    if (!pool_ready(conn)) return 503;
    return list ? tags_list(conn) : tags_values(conn);
}

static int handle_config_tags(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (rest_options(conn)) return 204;
    const char *m = mg_get_request_info(conn)->request_method;
    if (!strcmp(m, "GET")) {
        struct json_object *o = json_object_new_object();
        json_object_object_add(o, "tags", tag_registry_edits());
        rest_reply_json(conn, 200, o);
        return 200;
    }
    if (strcmp(m, "POST") != 0) { rest_reply_error(conn, 405, "method not allowed"); return 405; }

    struct json_object *root = rest_read_json(conn, 256 * 1024), *tags = NULL;
    if (!root) return 400;
    if (!json_object_object_get_ex(root, "tags", &tags) || !json_object_is_type(tags, json_type_object)) {
        json_object_put(root);
        rest_reply_error(conn, 400, "missing tags object");
        return 400;
    }
    char err[200] = "";
    int rc = tag_registry_patch(tags, err, sizeof(err));
    json_object_put(root);
    if (rc != 0) {
        int code = rc == -2 ? 500 : 400;
        rest_reply_error(conn, code, err);
        return code;
    }
    rest_reply_empty(conn, 204);
    return 204;
}

void rest_tags_register(struct mg_context *ctx)
{
    mg_set_request_handler(ctx, "/api/tags", handle_tags, NULL);
    mg_set_request_handler(ctx, "/api/config/tags", handle_config_tags, NULL);
}
