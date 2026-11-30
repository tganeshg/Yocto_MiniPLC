/*
 * PLC REST API. This process edits, checks and stores projects; plc-compiler does
 * the compiling in a process of its own, and plc-runtime runs the result.
 *
 *   GET  /api/plc/project              draft: { rev, project }
 *   POST /api/plc/project              { rev, project } -> { rev }, 409 if somebody else saved
 *   POST /api/plc/check                { project } -> report
 *   POST /api/plc/test                 { project } -> report with test results
 *   POST /api/plc/apply                { rev, force, comment } applies the saved draft
 *   GET  /api/plc/applied              { project, report, version, time, comment }
 *   GET  /api/plc/versions             last versions
 *   POST /api/plc/rollback             { version }
 *   POST /api/plc/run|stop|reset|clearstats
 *   GET  /api/plc/status
 *   POST /api/plc/online               { hash, i: [cells], f: [cells] } live values
 *   POST /api/plc/sim                  { start, project } | { sid, cmd, ... } | { sid, stop }
 *
 * Design: meta-miniplc/Docs/design/02-plc.md
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "rest_plc.h"
#include "rest_util.h"
#include "../core/paths.h"
#include "../core/tag_registry.h"

#include "plc_shm.h"

#include <civetweb.h>
#include <json-c/json.h>
#include <mdcu_pool.h>
#include <mdcu_tag.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define COMPILER     "/usr/bin/plc-compiler"
#define F_DRAFT      MINIPLC_PLC_DIR "/project.json"
#define F_APPLIED    MINIPLC_PLC_DIR "/applied.json"
#define F_IMAGE      MINIPLC_PLC_DIR "/applied.img"
#define KEEP         5
#define MAX_BODY     (1024 * 1024)
#define MAX_OUTPUT   (4 * 1024 * 1024)
#define COMPILE_MS   45000
#define SIM_IDLE_S   60

/* ===== small helpers =================================================== */

static struct json_object *parse(const char *txt, size_t n)
{
    struct json_tokener *t = json_tokener_new_ex(64);     /* ladder branches nest deeply */
    struct json_object *o = t ? json_tokener_parse_ex(t, txt, (int)n) : NULL;
    if (t) json_tokener_free(t);
    return o;
}

static char *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    char *b = NULL;
    long sz;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (sz = ftell(f)) >= 0 && sz <= MAX_OUTPUT && (b = malloc((size_t)sz + 1)) != NULL) {
        rewind(f);
        *n = fread(b, 1, (size_t)sz, f);
        b[*n] = '\0';
    }
    fclose(f);
    return b;
}

static struct json_object *load(const char *path)
{
    size_t n = 0;
    char *b = read_file(path, &n);
    struct json_object *o = b ? parse(b, n + 1) : NULL;
    free(b);
    if (o && !json_object_is_type(o, json_type_object)) { json_object_put(o); o = NULL; }
    return o;
}

static int save(const char *path, struct json_object *o)
{
    (void)mkdir("/etc/plc", 0755);
    (void)mkdir(MINIPLC_PLC_DIR, 0755);
    return tag_write_file(path, json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN), 0644);
}

static int copy_file(const char *from, const char *to)
{
    size_t n = 0;
    char *b = read_file(from, &n), tmp[200];
    if (!b) return -1;
    snprintf(tmp, sizeof(tmp), "%s.new", to);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    bool ok = fd >= 0 && write(fd, b, n) == (ssize_t)n && fsync(fd) == 0;
    if (fd >= 0) close(fd);
    free(b);
    if (ok && rename(tmp, to) == 0) return 0;
    unlink(tmp);
    return -1;
}

static struct json_object *get(struct json_object *o, const char *k, enum json_type t)
{
    struct json_object *j = NULL;
    return o && json_object_object_get_ex(o, k, &j) && json_object_is_type(j, t) ? j : NULL;
}
static int get_int(struct json_object *o, const char *k, int d)
{
    struct json_object *j = get(o, k, json_type_int);
    return j ? json_object_get_int(j) : d;
}
static bool get_bool(struct json_object *o, const char *k)
{
    struct json_object *j = get(o, k, json_type_boolean);
    return j && json_object_get_boolean(j);
}
static const char *get_str(struct json_object *o, const char *k)
{
    struct json_object *j = get(o, k, json_type_string);
    return j ? json_object_get_string(j) : "";
}
static void add_int(struct json_object *o, const char *k, int64_t v) { json_object_object_add(o, k, json_object_new_int64(v)); }
static void add_str(struct json_object *o, const char *k, const char *v) { json_object_object_add(o, k, json_object_new_string(v)); }
static void add_bool(struct json_object *o, const char *k, bool v) { json_object_object_add(o, k, json_object_new_boolean(v)); }

/* ===== plc-runtime ===================================================== */

static plc_shm_t *shm(void)
{
    static plc_shm_t *s;
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    if (!s) s = plc_shm_open(false);
    pthread_mutex_unlock(&m);
    return s;
}

/* "ok" or an error text in out. 0 / -1. */
static int runtime_cmd(const char *cmd, char *out, size_t n)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    struct timeval tv = { .tv_sec = 10 };
    char buf[256] = "";
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", PLC_SOCKET);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { snprintf(out, n, "internal error"); return -1; }
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    ssize_t k = -1;
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0 && send(s, cmd, strlen(cmd), MSG_NOSIGNAL) > 0)
        k = recv(s, buf, sizeof(buf) - 1, 0);
    close(s);
    if (k <= 0) { snprintf(out, n, "the PLC runtime does not answer"); return -1; }
    buf[k] = '\0';
    buf[strcspn(buf, "\n")] = '\0';
    if (!strncmp(buf, "ok", 2)) { snprintf(out, n, "ok"); return 0; }
    snprintf(out, n, "%s", !strncmp(buf, "error ", 6) ? buf + 6 : buf);
    return -1;
}

static bool runtime_alive(const plc_status_t *st)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    int64_t now = (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
    return st->beat_ns && now - st->beat_ns < 3000000000LL;
}

/* ===== plc-compiler ==================================================== */

typedef struct { pid_t pid; int in, out; } child_t;

static int child_start(child_t *c, const char *mode, const char *file)
{
    int a[2], b[2];
    if (pipe2(a, O_CLOEXEC) != 0) return -1;
    if (pipe2(b, O_CLOEXEC) != 0) { close(a[0]); close(a[1]); return -1; }
    c->pid = fork();
    if (c->pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        pthread_sigmask(SIG_SETMASK, &none, NULL);
        dup2(a[0], 0);
        dup2(b[1], 1);
        execl(COMPILER, COMPILER, mode, file, (char *)NULL);
        _exit(127);
    }
    close(a[0]);
    close(b[1]);
    if (c->pid < 0) { close(a[1]); close(b[0]); return -1; }
    c->in = a[1];
    c->out = b[0];
    fcntl(c->in, F_SETFL, O_NONBLOCK);
    fcntl(c->out, F_SETFL, O_NONBLOCK);
    return 0;
}

static void child_end(child_t *c)
{
    if (c->in >= 0) close(c->in);
    if (c->out >= 0) close(c->out);
    if (c->pid > 0) {
        kill(c->pid, SIGKILL);
        while (waitpid(c->pid, NULL, 0) < 0 && errno == EINTR) { }
    }
    c->pid = -1;
    c->in = c->out = -1;
}

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Write all of txt, then read until end of file (line = false) or one line. */
static char *child_talk(child_t *c, const char *txt, bool line, int timeout_ms)
{
    size_t left = strlen(txt), cap = 65536, n = 0;
    char *b = malloc(cap);
    int64_t end = mono_ms() + timeout_ms;
    if (!b) return NULL;
    for (;;) {
        struct pollfd p[2] = { { .fd = c->out, .events = POLLIN }, { .fd = left ? c->in : -1, .events = POLLOUT } };
        int64_t ms = end - mono_ms();
        if (ms <= 0 || poll(p, 2, (int)ms) < 0) break;
        if (p[1].revents & (POLLOUT | POLLERR)) {
            ssize_t k = write(c->in, txt, left);
            if (k > 0) { txt += k; left -= (size_t)k; }
            else if (k < 0 && errno != EAGAIN && errno != EINTR) left = 0;
            if (!left && !line) { close(c->in); c->in = -1; }
        }
        if (p[0].revents & (POLLIN | POLLHUP)) {
            if (n + 4096 >= cap) {
                char *nb = cap < MAX_OUTPUT ? realloc(b, cap * 2) : NULL;
                if (!nb) break;
                b = nb;
                cap *= 2;
            }
            ssize_t k = read(c->out, b + n, cap - n - 1);
            if (k > 0) {
                n += (size_t)k;
                b[n] = '\0';
                if (line && b[n - 1] == '\n') return b;
            } else if (k == 0) {
                if (!line && n) { b[n] = '\0'; return b; }
                break;
            }
        }
    }
    free(b);
    return NULL;
}

static struct json_object *tags_json(void)
{
    struct json_object *arr = json_object_new_array();
    uint32_t n = mdcu_pool_is_open() ? mdcu_tag_count() : 0;
    for (uint32_t i = 0; i < n; i++) {
        mdcu_tag_ref_t r;
        mdcu_tag_desc_t d;
        if (mdcu_tag_at(i, &r) != 0 || mdcu_tag_desc(&r, &d) != 0) continue;
        struct json_object *t = json_object_new_object();
        add_str(t, "id", d.id);
        add_str(t, "type", mdcu_tag_type_name((mdcu_tag_type_t)d.type));
        add_str(t, "source", d.source);
        add_int(t, "count", d.count);
        add_int(t, "address", d.address);
        add_int(t, "words", mdcu_tag_words(&d));
        json_object_object_add(t, "scale", json_object_new_double(d.scale));
        json_object_object_add(t, "offset", json_object_new_double(d.offset));
        json_object_array_add(arr, t);
    }
    return arr;
}

static char *request_text(struct json_object *project)
{
    struct json_object *o = json_object_new_object();
    json_object_object_add(o, "project", json_object_get(project));
    json_object_object_add(o, "tags", tags_json());
    const char *js = json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN);
    char *t = NULL;
    if (asprintf(&t, "%s\n", js) < 0) t = NULL;
    json_object_put(o);
    return t;
}

/* Report, or NULL. One at a time: the device is small. */
static struct json_object *compile(const char *mode, const char *file, struct json_object *project)
{
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    child_t c = { -1, -1, -1 };
    struct json_object *rep = NULL;
    char *txt = request_text(project), *out = NULL;
    if (!txt) return NULL;
    pthread_mutex_lock(&m);
    if (child_start(&c, mode, file) == 0) out = child_talk(&c, txt, false, COMPILE_MS);
    int st = 0;
    if (out && c.pid > 0 && waitpid(c.pid, &st, 0) == c.pid) c.pid = -1;
    child_end(&c);
    pthread_mutex_unlock(&m);
    free(txt);
    if (out && WIFEXITED(st) && WEXITSTATUS(st) == 0) rep = parse(out, strlen(out));
    free(out);
    return rep;
}

/* ===== project and versions ============================================ */

static pthread_mutex_t s_store = PTHREAD_MUTEX_INITIALIZER;     /* draft, applied, versions */

static struct json_object *draft(void)
{
    struct json_object *o = load(F_DRAFT);
    if (o && get(o, "project", json_type_object)) return o;
    if (o) json_object_put(o);
    o = json_object_new_object();
    add_int(o, "rev", 0);
    const char *d = "{\"cycleMs\":10,\"globals\":[],\"programs\":[],\"blocks\":[],\"tests\":[],\"inputs\":{},"
                    "\"outputs\":{\"hold\":[false,false,false,false]}}";
    json_object_object_add(o, "project", parse(d, strlen(d) + 1));
    return o;
}

static void version_path(char *p, size_t n, int v, const char *ext)
{
    snprintf(p, n, "%s/v%d.%s", MINIPLC_PLC_DIR, v, ext);
}

/* The version numbers in use: current - KEEP + 1 .. current. */
static int current_version(void)
{
    struct json_object *a = load(F_APPLIED);
    int v = get_int(a, "version", 0);
    if (a) json_object_put(a);
    return v;
}
static int newest_version(void)
{
    struct json_object *a = load(F_APPLIED);
    int v = get_int(a, "newest", get_int(a, "version", 0));
    if (a) json_object_put(a);
    return v;
}

/* Make applied.json / applied.img current in the runtime. Restores the files from
 * before if the runtime refuses. */
static int activate(struct json_object *applied, const char *img, char *err, size_t n)
{
    bool had = copy_file(F_IMAGE, F_IMAGE ".old") == 0 && copy_file(F_APPLIED, F_APPLIED ".old") == 0;
    if (copy_file(img, F_IMAGE) != 0 || save(F_APPLIED, applied) != 0) {
        snprintf(err, n, "cannot write to %s: %s", MINIPLC_PLC_DIR, strerror(errno));
        return -1;
    }
    tag_registry_rebuild();                       /* the PLC's tags exist before it runs */
    if (runtime_cmd("apply\n", err, n) == 0) return 0;
    if (had) {
        (void)rename(F_IMAGE ".old", F_IMAGE);
        (void)rename(F_APPLIED ".old", F_APPLIED);
    } else {
        unlink(F_IMAGE);
        unlink(F_APPLIED);
    }
    tag_registry_rebuild();
    return -1;
}

static int do_apply(struct mg_connection *conn, struct json_object *body)
{
    char err[200], img[] = MINIPLC_PLC_DIR "/build.img";
    struct json_object *d = draft(), *rep = NULL, *app = NULL, *project = get(d, "project", json_type_object);
    int code = 200;
    if (get_int(body, "rev", -1) != get_int(d, "rev", 0)) {
        rest_reply_error(conn, 409, "the project was changed by somebody else, load it again");
        json_object_put(d);
        return 409;
    }
    (void)mkdir("/etc/plc", 0755);
    (void)mkdir(MINIPLC_PLC_DIR, 0755);
    unlink(img);
    rep = compile("build", img, project);
    if (!rep) {
        rest_reply_error(conn, 500, "the PLC compiler failed");
        json_object_put(d);
        return 500;
    }
    bool ok = get_bool(rep, "ok"), tests = get_bool(rep, "testsOk");
    if (!ok || (!tests && !get_bool(body, "force"))) {
        /* the report says why; not an HTTP error so that the page can show it */
        add_bool(rep, "applied", false);
        add_bool(rep, "testsFailed", ok && !tests);
        json_object_put(d);
        rest_reply_json(conn, 200, rep);
        return 200;
    }
    int v = newest_version() + 1;
    char p[128];
    app = json_object_new_object();
    add_int(app, "version", v);
    add_int(app, "newest", v);
    add_int(app, "time", (int64_t)time(NULL));
    char comment[121];
    snprintf(comment, sizeof(comment), "%s", get_str(body, "comment"));
    add_str(app, "comment", comment);
    add_str(app, "hash", get_str(rep, "hash"));
    add_int(app, "rev", get_int(d, "rev", 0));
    json_object_object_add(app, "project", json_object_get(project));
    json_object_object_add(app, "report", json_object_get(rep));
    if (activate(app, img, err, sizeof(err)) != 0) {
        rest_reply_error(conn, 500, err);
        code = 500;
    } else {
        version_path(p, sizeof(p), v, "img");
        (void)copy_file(img, p);
        version_path(p, sizeof(p), v, "json");
        (void)save(p, app);
        for (int old = v - KEEP; old > 0 && old > v - KEEP - 10; old--) {
            version_path(p, sizeof(p), old, "img");
            unlink(p);
            version_path(p, sizeof(p), old, "json");
            unlink(p);
        }
        add_bool(rep, "applied", true);
        add_int(rep, "version", v);
        rest_reply_json(conn, 200, json_object_get(rep));
    }
    unlink(img);
    json_object_put(app);
    json_object_put(rep);
    json_object_put(d);
    return code;
}

static int do_rollback(struct mg_connection *conn, struct json_object *body)
{
    int v = get_int(body, "version", 0);
    char img[128], js[128], err[200];
    version_path(img, sizeof(img), v, "img");
    version_path(js, sizeof(js), v, "json");
    struct json_object *app = v > 0 ? load(js) : NULL;
    if (!app || access(img, R_OK) != 0) {
        if (app) json_object_put(app);
        rest_reply_error(conn, 404, "this version is not stored any more");
        return 404;
    }
    add_int(app, "newest", newest_version());
    int rc = activate(app, img, err, sizeof(err));
    json_object_put(app);
    if (rc != 0) { rest_reply_error(conn, 500, err); return 500; }
    rest_reply_empty(conn, 204);
    return 204;
}

static int versions(struct mg_connection *conn)
{
    struct json_object *arr = json_object_new_array(), *o = json_object_new_object();
    int cur = current_version(), top = newest_version();
    for (int v = top; v > 0 && v > top - KEEP; v--) {
        char p[128];
        version_path(p, sizeof(p), v, "json");
        struct json_object *a = load(p);
        if (!a) continue;
        struct json_object *e = json_object_new_object();
        add_int(e, "version", v);
        add_int(e, "time", get(a, "time", json_type_int) ? json_object_get_int64(get(a, "time", json_type_int)) : 0);
        add_str(e, "comment", get_str(a, "comment"));
        add_str(e, "hash", get_str(a, "hash"));
        add_bool(e, "current", v == cur);
        json_object_array_add(arr, e);
        json_object_put(a);
    }
    json_object_object_add(o, "versions", arr);
    rest_reply_json(conn, 200, o);
    return 200;
}

/* ===== status and live values ========================================== */

static int status(struct mg_connection *conn)
{
    static const char *const names[] = { "stop", "run", "fault" };
    static const char *const faults[] = { "", "array index out of range", "loop runs too long", "scan took too long",
                                          "the runtime crashed repeatedly", "digital I/O failed" };
    struct json_object *o = json_object_new_object();
    plc_status_t st;
    plc_shm_t *s = shm();
    bool ok = s && plc_shm_status(s, &st) && runtime_alive(&st);
    add_bool(o, "runtime", ok);
    if (ok) {
        char h[12];
        add_str(o, "state", names[st.state < 3 ? st.state : 0]);
        if (st.state == PLC_FAULT) {
            struct json_object *f = json_object_new_object();
            add_str(f, "text", faults[st.fault < 6 ? st.fault : 0]);
            char prog[PLC_NAME_LEN + 1];
            snprintf(prog, sizeof(prog), "%.*s", PLC_NAME_LEN, st.fault_prog);
            add_str(f, "prog", prog);
            add_int(f, "line", st.fault_line);
            json_object_object_add(o, "fault", f);
        }
        snprintf(h, sizeof(h), "%08x", st.image_crc);
        add_str(o, "hash", st.image_crc ? h : "");
        add_int(o, "cycleUs", st.cycle_us);
        add_bool(o, "gpio", st.gpio_ok);
        add_bool(o, "realtime", st.realtime);
        add_int(o, "cycles", (int64_t)st.cycles);
        add_int(o, "scans", (int64_t)st.scans);
        add_int(o, "missed", (int64_t)st.missed);
        add_int(o, "scanUs", st.scan_us);
        add_int(o, "scanAvgUs", st.scan_avg_us);
        add_int(o, "scanMaxUs", st.scan_max_us);
        add_int(o, "lateUs", st.late_us);
        add_int(o, "lateMaxUs", st.late_max_us);
        struct json_object *hist = json_object_new_array();
        for (int i = 0; i < PLC_LATE_BUCKETS; i++) json_object_array_add(hist, json_object_new_int64(st.late_hist[i]));
        json_object_object_add(o, "lateHist", hist);
        add_int(o, "mathErrors", st.math_errors);
        add_int(o, "crashes", st.crashes);
        add_int(o, "di", st.di);
        add_int(o, "do", st.dout);
    }
    struct json_object *a = load(F_APPLIED);
    if (a) {
        add_int(o, "version", get_int(a, "version", 0));
        add_int(o, "appliedTime", get(a, "time", json_type_int) ? json_object_get_int64(get(a, "time", json_type_int)) : 0);
        add_int(o, "appliedRev", get_int(a, "rev", 0));
        add_str(o, "appliedHash", get_str(a, "hash"));
        json_object_put(a);
    }
    rest_reply_json(conn, 200, o);
    return 200;
}

static int online(struct mg_connection *conn, struct json_object *body)
{
    uint16_t cells[600];
    plc_cell_t v[600];
    struct json_object *li = get(body, "i", json_type_array), *lf = get(body, "f", json_type_array);
    size_t ni = li ? json_object_array_length(li) : 0, nf = lf ? json_object_array_length(lf) : 0;
    if (ni + nf > 600) { rest_reply_error(conn, 400, "too many values"); return 400; }
    for (size_t k = 0; k < ni + nf; k++) {
        int c = json_object_get_int(json_object_array_get_idx(k < ni ? li : lf, k < ni ? k : k - ni));
        cells[k] = c < 0 || c > 0xFFFE ? 0xFFFE : (uint16_t)c;
    }
    plc_shm_t *s = shm();
    plc_status_t st;
    if (!s || !plc_shm_status(s, &st) || !runtime_alive(&st)) { rest_reply_error(conn, 503, "the PLC runtime is not running"); return 503; }
    uint32_t crc = plc_shm_cells(s, cells, v, (unsigned)(ni + nf));
    char h[12];
    snprintf(h, sizeof(h), "%08x", crc);
    if (!crc || strcmp(h, get_str(body, "hash"))) { rest_reply_error(conn, 409, "another program is running"); return 409; }
    struct json_object *o = json_object_new_object(), *ai = json_object_new_array(), *af = json_object_new_array();
    for (size_t k = 0; k < ni; k++) json_object_array_add(ai, json_object_new_int64(v[k].i));
    for (size_t k = 0; k < nf; k++) {
        double x = v[ni + k].f;
        json_object_array_add(af, isfinite(x) ? json_object_new_double(x) : NULL);
    }
    add_str(o, "state", st.state == PLC_RUN ? "run" : st.state == PLC_FAULT ? "fault" : "stop");
    json_object_object_add(o, "i", ai);
    json_object_object_add(o, "f", af);
    rest_reply_json(conn, 200, o);
    return 200;
}

/* ===== simulator ======================================================= */

static struct {
    pthread_mutex_t m;
    child_t  c;
    unsigned sid;
    int64_t  used;
} s_sim = { .m = PTHREAD_MUTEX_INITIALIZER, .c = { -1, -1, -1 } };

/* Started by the last user of the page; ends when nobody asks for a minute. */
static void sim_reap(void)
{
    if (s_sim.c.pid > 0 && mono_ms() - s_sim.used > SIM_IDLE_S * 1000) child_end(&s_sim.c);
}

static int sim(struct mg_connection *conn, struct json_object *body)
{
    struct json_object *project = get(body, "project", json_type_object), *o = NULL;
    char *txt = NULL, *out = NULL;
    int code = 200;
    pthread_mutex_lock(&s_sim.m);
    sim_reap();
    if (get_bool(body, "start")) {
        child_end(&s_sim.c);
        txt = project ? request_text(project) : NULL;
        if (txt && child_start(&s_sim.c, "sim", NULL) == 0) out = child_talk(&s_sim.c, txt, true, COMPILE_MS);
        o = out ? parse(out, strlen(out)) : NULL;
        if (!o) { child_end(&s_sim.c); code = 500; }
        else {
            s_sim.used = mono_ms();
            add_int(o, "sid", ++s_sim.sid);
            if (!get_bool(o, "ok")) child_end(&s_sim.c);
        }
    } else if (get_int(body, "sid", -1) != (int)s_sim.sid || s_sim.c.pid <= 0) {
        code = 409;
    } else if (get_bool(body, "stop")) {
        child_end(&s_sim.c);
        o = json_object_new_object();
    } else {
        s_sim.used = mono_ms();
        if (asprintf(&txt, "%s\n", json_object_to_json_string_ext(body, JSON_C_TO_STRING_PLAIN)) < 0) txt = NULL;
        out = txt ? child_talk(&s_sim.c, txt, true, 15000) : NULL;
        o = out ? parse(out, strlen(out)) : NULL;
        if (!o) { child_end(&s_sim.c); code = 500; }
    }
    pthread_mutex_unlock(&s_sim.m);
    free(txt);
    free(out);
    if (code == 409) rest_reply_error(conn, 409, "the simulation has ended");
    else if (code != 200) rest_reply_error(conn, code, "the simulator failed");
    else rest_reply_json(conn, 200, o);
    return code;
}

/* ===== dispatch ======================================================== */

/* Like rest_read_json(), for deeply nested projects. */
static struct json_object *body_json(struct mg_connection *conn)
{
    long long cl = mg_get_request_info(conn)->content_length, got = 0;
    if (cl < 0 || cl > MAX_BODY) { rest_reply_error(conn, 400, "the project is too big"); return NULL; }
    if (cl == 0) return json_object_new_object();
    char *b = malloc((size_t)cl + 1);
    if (!b) { rest_reply_error(conn, 500, "out of memory"); return NULL; }
    while (got < cl) {
        int n = mg_read(conn, b + got, (size_t)(cl - got));
        if (n <= 0) break;
        got += n;
    }
    b[got] = '\0';
    struct json_object *o = parse(b, (size_t)got + 1);
    free(b);
    if (!o || !json_object_is_type(o, json_type_object)) {
        if (o) json_object_put(o);
        rest_reply_error(conn, 400, "invalid json");
        return NULL;
    }
    return o;
}

static int handle_get(struct mg_connection *conn, const char *what)
{
    int rc = 200;
    if (!strcmp(what, "status")) return status(conn);
    pthread_mutex_lock(&s_store);
    if (!strcmp(what, "project")) rest_reply_json(conn, 200, draft());
    else if (!strcmp(what, "versions")) rc = versions(conn);
    else if (!strcmp(what, "applied")) {
        struct json_object *a = load(F_APPLIED);
        if (a) rest_reply_json(conn, 200, a);
        else { rest_reply_error(conn, 404, "no program has been applied yet"); rc = 404; }
    } else { rest_reply_error(conn, 404, "not found"); rc = 404; }
    pthread_mutex_unlock(&s_store);
    return rc;
}

static int handle_post(struct mg_connection *conn, const char *what, struct json_object *body)
{
    struct json_object *project = get(body, "project", json_type_object);
    char err[200];
    int rc = 200;

    if (!strcmp(what, "run") || !strcmp(what, "stop") || !strcmp(what, "reset") || !strcmp(what, "clearstats")) {
        char cmd[24];
        snprintf(cmd, sizeof(cmd), "%s\n", what);
        if (runtime_cmd(cmd, err, sizeof(err)) == 0) { rest_reply_empty(conn, 204); return 204; }
        rest_reply_error(conn, 409, err);
        return 409;
    }
    if (!strcmp(what, "check") || !strcmp(what, "test")) {
        struct json_object *rep = project ? compile(what, NULL, project) : NULL;
        if (rep) { rest_reply_json(conn, 200, rep); return 200; }
        rest_reply_error(conn, project ? 500 : 400, project ? "the PLC compiler failed" : "missing project");
        return project ? 500 : 400;
    }
    if (!strcmp(what, "online")) return online(conn, body);
    if (!strcmp(what, "sim")) return sim(conn, body);

    pthread_mutex_lock(&s_store);
    if (!strcmp(what, "project")) {
        struct json_object *d = draft(), *o;
        int rev = get_int(d, "rev", 0);
        if (!project) { rest_reply_error(conn, 400, "missing project"); rc = 400; }
        else if (get_int(body, "rev", -1) != rev) {
            rest_reply_error(conn, 409, "the project was changed by somebody else, load it again");
            rc = 409;
        } else {
            add_int(d, "rev", rev + 1);
            json_object_object_add(d, "project", json_object_get(project));
            if (save(F_DRAFT, d) != 0) { rest_reply_error(conn, 500, "cannot save the project"); rc = 500; }
            else {
                o = json_object_new_object();
                add_int(o, "rev", rev + 1);
                rest_reply_json(conn, 200, o);
            }
        }
        json_object_put(d);
    }
    else if (!strcmp(what, "apply")) rc = do_apply(conn, body);
    else if (!strcmp(what, "rollback")) rc = do_rollback(conn, body);
    else { rest_reply_error(conn, 404, "not found"); rc = 404; }
    pthread_mutex_unlock(&s_store);
    return rc;
}

static int handle_plc(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (rest_options(conn)) return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    const char *uri = ri->local_uri;
    if (strncmp(uri, "/api/plc/", 9) != 0) { rest_reply_error(conn, 404, "not found"); return 404; }
    if (!strcmp(ri->request_method, "GET")) return handle_get(conn, uri + 9);
    if (strcmp(ri->request_method, "POST") != 0) { rest_reply_error(conn, 405, "method not allowed"); return 405; }
    struct json_object *body = body_json(conn);
    if (!body) return 400;
    int rc = handle_post(conn, uri + 9, body);
    json_object_put(body);
    return rc;
}

void rest_plc_register(struct mg_context *ctx)
{
    signal(SIGPIPE, SIG_IGN);
    mg_set_request_handler(ctx, "/api/plc", handle_plc, NULL);
}

void rest_plc_stop(void)
{
    pthread_mutex_lock(&s_sim.m);
    child_end(&s_sim.c);
    pthread_mutex_unlock(&s_sim.m);
}
