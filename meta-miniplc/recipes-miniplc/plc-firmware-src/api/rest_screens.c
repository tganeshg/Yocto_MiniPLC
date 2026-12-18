/* Screens: user pages for the display, see rest_screens.h. */
#include "rest_screens.h"
#include "rest_util.h"
#include "screens_config.h"

#include <mdcu_pool.h>
#include <mdcu_tag.h>

#include <civetweb.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static scr_config_t s_cfg;          /* under s_lock */
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

static void picture_path(const char *name, char *out, size_t n)
{
    snprintf(out, n, "%s/%s%s", SCR_PICTURE_DIR, name, SCR_PIC_SUFFIX);
}

static bool picture_exists(const char *name)
{
    char p[256];
    picture_path(name, p, sizeof(p));
    return access(p, R_OK) == 0;
}

/* ---- checks a saved page needs beyond the file's own -------------------------- */

/* Range of a tag type; false for text. */
static bool type_range(mdcu_tag_type_t t, double *lo, double *hi, bool *whole)
{
    *whole = true;
    switch (t) {
    case MDCU_TT_BOOL: *lo = 0; *hi = 1; return true;
    case MDCU_TT_U16:  *lo = 0; *hi = 65535; return true;
    case MDCU_TT_I16:  *lo = -32768; *hi = 32767; return true;
    case MDCU_TT_U32:  *lo = 0; *hi = 4294967295.0; return true;
    case MDCU_TT_I32:  *lo = -2147483648.0; *hi = 2147483647.0; return true;
    case MDCU_TT_U64:  *lo = 0; *hi = 9007199254740992.0; return true;              /* exact in a double */
    case MDCU_TT_I64:  *lo = -9007199254740992.0; *hi = 9007199254740992.0; return true;
    case MDCU_TT_F32:  *whole = false; *lo = -3.4e38; *hi = 3.4e38; return true;
    case MDCU_TT_F64:  *whole = false; *lo = -1.7e308; *hi = 1.7e308; return true;
    default:           return false;
    }
}

/* A button or input whose PLC variable is in the tag table must fit its type. A
 * variable that is not there yet (no program applied) is accepted: the display
 * shows "no tag" and the PLC refuses a value it cannot take. */
static int write_check(const scr_object_t *o, char *why, size_t n)
{
    mdcu_tag_ref_t ref;
    mdcu_tag_desc_t d;
    if (!mdcu_pool_is_open() || mdcu_tag_find(o->tags[0], &ref) != 0 || mdcu_tag_desc(&ref, &d) != 0) return 0;
    mdcu_tag_type_t t = (mdcu_tag_type_t)d.type;
    const char *tn = mdcu_tag_type_name(t);
    double lo, hi;
    bool whole;
    if (!type_range(t, &lo, &hi, &whole)) { snprintf(why, n, "'%s' is text; buttons and inputs need a number or BOOL", o->tags[0]); return -1; }
    if (o->type == SCR_BUTTON && o->action == SCR_ACT_TOGGLE) {
        if (t == MDCU_TT_BOOL) return 0;
        snprintf(why, n, "toggle needs a BOOL variable; '%s' is %s", o->tags[0], tn);
        return -1;
    }
    if (o->type == SCR_BUTTON) {
        if (o->value < lo || o->value > hi || (whole && o->value != floor(o->value))) {
            snprintf(why, n, "value %g does not fit '%s' (%s, %g to %g%s)", o->value, o->tags[0], tn, lo, hi, whole ? ", whole numbers" : "");
            return -1;
        }
        return 0;
    }
    if (t == MDCU_TT_BOOL) { snprintf(why, n, "'%s' is BOOL; use a button", o->tags[0]); return -1; }
    if (o->min < lo || o->max > hi) {
        snprintf(why, n, "min and max must lie within %g to %g ('%s' is %s)", lo, hi, o->tags[0], tn);
        return -1;
    }
    return 0;
}

static int extra_checks(const scr_config_t *c, char *err, size_t en)
{
    for (uint32_t i = 0; i < c->n_pages; i++) {
        uint32_t n;
        const scr_object_t *o = scr_page_objects(c, i, &n);
        for (uint32_t k = 0; k < n; k++) {
            char why[200];
            if (o[k].type == SCR_PICTURE && !picture_exists(o[k].picture)) {
                snprintf(err, en, "pages[%u].objects[%u].picture: '%s' is not on the device; upload it first", i, k, o[k].picture);
                return -1;
            }
            if (scr_writes(&o[k]) && write_check(&o[k], why, sizeof(why)) != 0) {
                snprintf(err, en, "pages[%u].objects[%u].tag: %s", i, k, why);
                return -1;
            }
        }
    }
    return 0;
}

/* ---- pages ---------------------------------------------------------------------- */

static struct json_object *limits_json(void)
{
    struct json_object *l = json_object_new_object(), *sz = json_object_new_array();
    json_object_object_add(l, "pages", json_object_new_int(SCR_MAX_PAGES));
    json_object_object_add(l, "objects", json_object_new_int(SCR_MAX_OBJECTS));
    json_object_object_add(l, "canvasWidth", json_object_new_int(SCR_CANVAS_W));
    json_object_object_add(l, "canvasHeight", json_object_new_int(SCR_CANVAS_H));
    json_object_object_add(l, "minSize", json_object_new_int(SCR_MIN_SIZE));
    const int sizes[] = { 14, 16, 24, 32, 48 };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) json_object_array_add(sz, json_object_new_int(sizes[i]));
    json_object_object_add(l, "textSizes", sz);
    json_object_object_add(l, "trendTags", json_object_new_int(SCR_MAX_TREND_TAGS));
    json_object_object_add(l, "trendMinutes", json_object_new_int(SCR_TREND_MINUTES));
    json_object_object_add(l, "bands", json_object_new_int(SCR_MAX_BANDS));
    json_object_object_add(l, "decimals", json_object_new_int(SCR_MAX_DECIMALS));
    json_object_object_add(l, "nameBytes", json_object_new_int(SCR_NAME_LEN - 1));
    json_object_object_add(l, "labelBytes", json_object_new_int(SCR_LABEL_LEN - 1));
    json_object_object_add(l, "textBytes", json_object_new_int(SCR_TEXT_LEN - 1));
    json_object_object_add(l, "unitBytes", json_object_new_int(SCR_UNIT_LEN - 1));
    json_object_object_add(l, "pictureBytes", json_object_new_int(SCR_PIC_MAX_BYTES));
    json_object_object_add(l, "pictureTotal", json_object_new_int(SCR_PIC_MAX_TOTAL));
    json_object_object_add(l, "writePrefix", json_object_new_string(SCR_WRITE_PREFIX));
    return l;
}

static int get_pages(struct mg_connection *conn)
{
    char err[256];
    bool saved = access(SCR_CONFIG_FILE, F_OK) == 0;
    int rc = scr_load(SCR_CONFIG_FILE, &s_cfg, err, sizeof(err));
    struct json_object *o = scr_to_json(&s_cfg);
    json_object_object_add(o, "saved", json_object_new_boolean(saved));
    if (rc != 0) json_object_object_add(o, "fileError", json_object_new_string(err));
    json_object_object_add(o, "limits", limits_json());
    rest_reply_json(conn, 200, o);
    return 200;
}

static int post_pages(struct mg_connection *conn)
{
    struct json_object *doc = rest_read_json(conn, SCR_MAX_FILE);
    if (!doc) return 400;
    char err[256];
    int rc = scr_parse(doc, &s_cfg, err, sizeof(err));
    json_object_put(doc);
    if (rc == 0) rc = extra_checks(&s_cfg, err, sizeof(err));
    if (rc != 0) {
        rest_reply_error(conn, 400, err);
        return 400;
    }
    (void)mkdir("/etc/plc", 0755);
    if (scr_save(SCR_CONFIG_FILE, &s_cfg, err, sizeof(err)) != 0) {
        fprintf(stderr, "[SCREENS] %s\n", err);
        rest_reply_error(conn, 500, "cannot write the pages");
        return 500;
    }
    fprintf(stderr, "[SCREENS] saved: %u pages, %u objects\n", s_cfg.n_pages, s_cfg.n_objects);
    rest_reply_json(conn, 200, scr_to_json(&s_cfg));
    return 200;
}

static int handle_pages(struct mg_connection *conn, void *cb)
{
    (void)cb;
    if (rest_options(conn)) return 204;
    const char *m = mg_get_request_info(conn)->request_method;
    int rc = 0;
    pthread_mutex_lock(&s_lock);
    if (!strcmp(m, "GET")) rc = get_pages(conn);
    else if (!strcmp(m, "POST")) rc = post_pages(conn);
    pthread_mutex_unlock(&s_lock);
    if (rc) return rc;
    rest_reply_error(conn, 405, "method not allowed");
    return 405;
}

/* ---- pictures -------------------------------------------------------------------- */

/* Bytes of all pictures, except the one named (it is about to be replaced). */
static long long pictures_bytes(const char *except)
{
    long long total = 0;
    DIR *d = opendir(SCR_PICTURE_DIR);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        size_t n = strlen(e->d_name), sl = strlen(SCR_PIC_SUFFIX);
        if (n <= sl || strcmp(e->d_name + n - sl, SCR_PIC_SUFFIX)) continue;
        if (except && strlen(except) == n - sl && !strncmp(e->d_name, except, n - sl)) continue;
        char p[512];
        struct stat st;
        if (snprintf(p, sizeof(p), "%s/%s", SCR_PICTURE_DIR, e->d_name) >= (int)sizeof(p)) continue;
        if (stat(p, &st) == 0) total += st.st_size;
    }
    if (d) closedir(d);
    return total;
}

static void *read_file(const char *path, size_t max, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = malloc(max + 1);
    size_t n = buf ? fread(buf, 1, max + 1, f) : 0;
    fclose(f);
    if (!buf || n > max) { free(buf); return NULL; }
    *len = n;
    return buf;
}

static int list_pictures(struct mg_connection *conn)
{
    struct json_object *o = json_object_new_object(), *a = json_object_new_array();
    DIR *d = opendir(SCR_PICTURE_DIR);
    struct dirent *e;
    char *names[256];
    size_t nn = 0;
    while (d && (e = readdir(d)) && nn < 256) {
        size_t n = strlen(e->d_name), sl = strlen(SCR_PIC_SUFFIX);
        if (n <= sl || strcmp(e->d_name + n - sl, SCR_PIC_SUFFIX)) continue;
        names[nn] = strndup(e->d_name, n - sl);
        if (names[nn] && scr_picture_name_ok(names[nn])) nn++;
        else free(names[nn]);
    }
    if (d) closedir(d);
    for (size_t i = 1; i < nn; i++)                       /* sorted by name */
        for (size_t k = i; k > 0 && strcmp(names[k - 1], names[k]) > 0; k--) { char *t = names[k]; names[k] = names[k - 1]; names[k - 1] = t; }
    for (size_t i = 0; i < nn; i++) {
        char p[256];
        size_t len;
        uint16_t w = 0, h = 0;
        picture_path(names[i], p, sizeof(p));
        void *buf = read_file(p, SCR_PIC_MAX_BYTES, &len);
        if (buf && scr_picture_check(buf, len, &w, &h, NULL, 0) == 0) {
            struct json_object *x = json_object_new_object();
            json_object_object_add(x, "name", json_object_new_string(names[i]));
            json_object_object_add(x, "width", json_object_new_int(w));
            json_object_object_add(x, "height", json_object_new_int(h));
            json_object_object_add(x, "bytes", json_object_new_int64((int64_t)len));
            json_object_array_add(a, x);
        }
        free(buf);
        free(names[i]);
    }
    json_object_object_add(o, "pictures", a);
    json_object_object_add(o, "usedBytes", json_object_new_int64(pictures_bytes(NULL)));
    json_object_object_add(o, "maxBytes", json_object_new_int(SCR_PIC_MAX_BYTES));
    json_object_object_add(o, "maxTotal", json_object_new_int(SCR_PIC_MAX_TOTAL));
    rest_reply_json(conn, 200, o);
    return 200;
}

static int get_picture(struct mg_connection *conn, const char *name)
{
    char p[256];
    size_t len;
    picture_path(name, p, sizeof(p));
    void *buf = read_file(p, SCR_PIC_MAX_BYTES, &len);
    if (!buf) { rest_reply_error(conn, 404, "no such picture"); return 404; }
    mg_printf(conn, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %zu\r\n"
                    "Cache-Control: no-cache\r\nConnection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n", len);
    mg_write(conn, buf, len);
    free(buf);
    return 200;
}

static int put_picture(struct mg_connection *conn, const char *name)
{
    long long cl = mg_get_request_info(conn)->content_length, got = 0;
    char err[200];
    if (cl <= 0 || cl > SCR_PIC_MAX_BYTES) {
        snprintf(err, sizeof(err), "picture: 1 byte to %d kB", SCR_PIC_MAX_BYTES / 1024);
        rest_reply_error(conn, 400, err);
        return 400;
    }
    uint8_t *buf = malloc((size_t)cl);
    if (!buf) { rest_reply_error(conn, 500, "out of memory"); return 500; }
    while (got < cl) {
        int n = mg_read(conn, buf + got, (size_t)(cl - got));
        if (n <= 0) break;
        got += n;
    }
    uint16_t w, h;
    int rc = 400;
    if (got != cl) snprintf(err, sizeof(err), "picture: the upload was cut off");
    else if (scr_picture_check(buf, (size_t)got, &w, &h, err, sizeof(err)) != 0) {}
    else if (pictures_bytes(name) + got > SCR_PIC_MAX_TOTAL)
        snprintf(err, sizeof(err), "picture: all pictures together may use %d MB; delete one first", SCR_PIC_MAX_TOTAL >> 20);
    else rc = 0;
    if (rc == 0) {
        char p[256], tmp[264];
        picture_path(name, p, sizeof(p));
        snprintf(tmp, sizeof(tmp), "%s.new", p);
        (void)mkdir("/etc/plc", 0755);
        (void)mkdir(SCR_PICTURE_DIR, 0755);
        int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        bool ok = fd >= 0 && write(fd, buf, (size_t)got) == got && fchmod(fd, 0644) == 0 && fsync(fd) == 0;
        if (fd >= 0) ok = close(fd) == 0 && ok;
        if (!ok || rename(tmp, p) != 0) {
            unlink(tmp);
            snprintf(err, sizeof(err), "cannot write the picture");
            rc = 500;
        }
    }
    free(buf);
    if (rc) { rest_reply_error(conn, rc, err); return rc; }
    fprintf(stderr, "[SCREENS] picture %s saved, %ux%u\n", name, w, h);
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "name", json_object_new_string(name));
    json_object_object_add(o, "width", json_object_new_int(w));
    json_object_object_add(o, "height", json_object_new_int(h));
    json_object_object_add(o, "bytes", json_object_new_int64(got));
    rest_reply_json(conn, 200, o);
    return 200;
}

static int delete_picture(struct mg_connection *conn, const char *name)
{
    char err[256], p[256];
    if (scr_load(SCR_CONFIG_FILE, &s_cfg, err, sizeof(err)) == 0)
        for (uint32_t i = 0; i < s_cfg.n_pages; i++) {
            uint32_t n;
            const scr_object_t *o = scr_page_objects(&s_cfg, i, &n);
            for (uint32_t k = 0; k < n; k++)
                if (o[k].type == SCR_PICTURE && !strcmp(o[k].picture, name)) {
                    snprintf(err, sizeof(err), "page '%s' uses this picture; remove it there first", s_cfg.pages[i].name);
                    rest_reply_error(conn, 409, err);
                    return 409;
                }
        }
    picture_path(name, p, sizeof(p));
    if (unlink(p) != 0) {
        rest_reply_error(conn, errno == ENOENT ? 404 : 500, errno == ENOENT ? "no such picture" : "cannot delete the picture");
        return errno == ENOENT ? 404 : 500;
    }
    fprintf(stderr, "[SCREENS] picture %s deleted\n", name);
    rest_reply_empty(conn, 204);
    return 204;
}

static int handle_pictures(struct mg_connection *conn, void *cb)
{
    (void)cb;
    if (rest_options(conn)) return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    const char *m = ri->request_method, *uri = ri->local_uri;
    const char *base = "/api/screens/pictures";
    size_t bl = strlen(base);
    if (strncmp(uri, base, bl) != 0) { rest_reply_error(conn, 404, "not found"); return 404; }
    uri += bl;
    if (!*uri || !strcmp(uri, "/")) {
        if (strcmp(m, "GET")) { rest_reply_error(conn, 405, "method not allowed"); return 405; }
        return list_pictures(conn);
    }
    const char *name = uri + 1;
    if (!scr_picture_name_ok(name)) { rest_reply_error(conn, 400, "picture name: use a-z, 0-9, _ and -, up to 32"); return 400; }
    int rc;
    pthread_mutex_lock(&s_lock);
    if (!strcmp(m, "GET")) rc = get_picture(conn, name);
    else if (!strcmp(m, "POST") || !strcmp(m, "PUT")) rc = put_picture(conn, name);
    else if (!strcmp(m, "DELETE")) rc = delete_picture(conn, name);
    else { rest_reply_error(conn, 405, "method not allowed"); rc = 405; }
    pthread_mutex_unlock(&s_lock);
    return rc;
}

void rest_screens_register(struct mg_context *ctx)
{
    scr_init(&s_cfg);
    /* civetweb takes the longest match, so .../pictures is not caught by the parent */
    mg_set_request_handler(ctx, "/api/screens/pictures", handle_pictures, NULL);
    mg_set_request_handler(ctx, "/api/screens", handle_pages, NULL);
}
