/*
 * Commands from plc-firmware over a Unix socket, one line each, reply "ok" or
 * "error <message>": run, stop, reset, clearstats, apply, ping.
 * Also keeps the run state and the retained variables on disk.
 */
#define _GNU_SOURCE
#include "plc_runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define RETAIN_PERIOD_MS 60000

static const char *dir(void) { const char *d = getenv("PLC_DIR"); return d ? d : PLC_DIR; }
static const char *sock_path(void) { const char *d = getenv("PLC_SOCKET"); return d ? d : PLC_SOCKET; }

static void pause_ms(long ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000 };
    nanosleep(&t, NULL);
}

static int write_file(const char *name, const void *data, size_t n)
{
    char path[256], tmp[264];
    snprintf(path, sizeof(path), "%s/%s", dir(), name);
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    bool ok = write(fd, data, n) == (ssize_t)n && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (!ok || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

/* ===== retained variables ============================================== */

/* Text: "<name> <type> <count> <hex> ..." per line, so that it survives a changed
 * program: only variables with the same name, type and size are taken over. */
static void retain_load(rt_prog_t *p)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/retain", dir());
    FILE *f = fopen(path, "r");
    char *line = NULL;
    size_t cap = 0;
    if (!f) return;
    while (getline(&line, &cap, f) > 0) {
        char name[PLC_ID_LEN];
        unsigned type, count;
        int at;
        if (sscanf(line, "%63s %u %u%n", name, &type, &count, &at) != 3) continue;
        for (uint32_t i = 0; i < p->x.img.hdr.n_syms; i++) {
            const plc_sym_t *s = &p->x.img.syms[i];
            if (!s->retain || s->type != type || s->count != count || strcmp(s->name, name)) continue;
            char *q = line + at, *e;
            plc_cell_t v[4096];
            unsigned k = 0;
            for (; k < count && k < 4096; k++, q = e) {
                errno = 0;
                v[k].i = (int64_t)strtoull(q, &e, 16);
                if (e == q || errno) break;
            }
            if (k == count) memcpy(&p->x.cell[s->cell], v, count * sizeof(plc_cell_t));
        }
    }
    free(line);
    fclose(f);
}

static void retain_save(const rt_prog_t *p, const plc_cell_t *cell)
{
    static char *last;
    static size_t last_n;
    char *buf = NULL;
    size_t n = 0;
    FILE *f = open_memstream(&buf, &n);
    if (!f) return;
    for (uint32_t i = 0; i < p->x.img.hdr.n_syms; i++) {
        const plc_sym_t *s = &p->x.img.syms[i];
        if (!s->retain) continue;
        fprintf(f, "%s %u %u", s->name, s->type, s->count);
        for (unsigned k = 0; k < s->count; k++) fprintf(f, " %llx", (unsigned long long)cell[s->cell + k].i);
        fputc('\n', f);
    }
    fclose(f);
    if (n && (n != last_n || memcmp(buf, last, n)) && write_file("retain", buf, n) == 0) {
        free(last);
        last = buf;
        last_n = n;
        return;
    }
    free(buf);
}

static bool has_retain(const rt_prog_t *p)
{
    for (uint32_t i = 0; p && i < p->x.img.hdr.n_syms; i++)
        if (p->x.img.syms[i].retain) return true;
    return false;
}

static void retain_tick(void)
{
    static plc_cell_t cell[PLC_MAX_CELLS];
    static uint16_t idx[PLC_MAX_CELLS];
    rt_prog_t *p = atomic_load(&rt.cur);
    if (!has_retain(p)) return;
    for (unsigned i = 0; i < PLC_MAX_CELLS; i++) idx[i] = (uint16_t)i;
    if (plc_shm_cells(rt.shm, idx, cell, p->x.img.hdr.n_cells) == p->x.img.hdr.crc) retain_save(p, cell);
}

/* ===== programs ======================================================== */

int rt_apply(const char *path, char *err, size_t en)
{
    plc_image_t im;
    if (plc_image_load_file(path, &im, err, en) != 0) return -1;
    rt_prog_t *p = calloc(1, sizeof(*p));
    if (!p || plc_exec_init(&p->x, &im) != 0) { free(p); snprintf(err, en, "out of memory"); return -1; }
    p->sin  = (rt_swap_t){ .mid = 2, .w = 0, .r = 1 };
    p->sout = (rt_swap_t){ .mid = 2, .w = 0, .r = 1 };
    rt_prog_t *old = atomic_load(&rt.cur);
    if (old) p->moves = plc_exec_moves(&old->x.img, &p->x.img, &p->n_moves);
    retain_load(p);
    if (old) {                                    /* newer than the file */
        plc_cell_t *c = p->x.cell;
        for (uint32_t i = 0; i < p->x.img.hdr.n_syms; i++)
            for (uint32_t k = 0; p->x.img.syms[i].retain && k < old->x.img.hdr.n_syms; k++) {
                const plc_sym_t *a = &old->x.img.syms[k], *b = &p->x.img.syms[i];
                if (a->type == b->type && a->count == b->count && !strcmp(a->name, b->name))
                    memcpy(&c[b->cell], &old->x.cell[a->cell], a->count * sizeof(*c));
            }
    }
    rt_exchange_fill(p);
    atomic_store(&rt.pending, p);
    for (int i = 0; i < 5000 && !atomic_load(&rt.retired); i++) pause_ms(1);
    rt_prog_t *gone = atomic_load(&rt.retired);
    if (!gone) {
        if (atomic_exchange(&rt.pending, NULL) == p) { plc_exec_free(&p->x); free(p->moves); free(p); }
        snprintf(err, en, "the scan does not respond");
        return -1;
    }
    /* the exchange thread may still hold the old one for up to one pass */
    uint32_t e = atomic_load(&rt.exchanges);
    for (int i = 0; i < 1000 && atomic_load(&rt.exchanges) - e < 2; i++) pause_ms(2);
    if (gone != p) {
        plc_exec_free(&gone->x);
        free(gone->moves);
        free(gone);
    }
    atomic_store(&rt.retired, NULL);
    return 0;
}

static bool wait_state(uint32_t s)
{
    for (int i = 0; i < 3000; i++) {
        if (atomic_load(&rt.state) == s) return true;
        pause_ms(1);
    }
    return false;
}

static void command(char *cmd, char *out, size_t n)
{
    char err[160] = "";
    snprintf(out, n, "ok\n");
    if (!strcmp(cmd, "ping")) return;
    if (!strcmp(cmd, "run")) {
        if (!atomic_load(&rt.cur)) { snprintf(out, n, "error there is no program\n"); return; }
        if (atomic_load(&rt.state) == PLC_FAULT) { snprintf(out, n, "error reset the fault first\n"); return; }
        atomic_store(&rt.want, PLC_RUN);
        if (!wait_state(PLC_RUN) && atomic_load(&rt.state) != PLC_FAULT) { snprintf(out, n, "error the scan does not respond\n"); return; }
        write_file("state", "run\n", 4);
    } else if (!strcmp(cmd, "stop")) {
        atomic_store(&rt.want, PLC_STOP);
        write_file("state", "stop\n", 5);
        for (int i = 0; i < 3000 && atomic_load(&rt.state) == PLC_RUN; i++) pause_ms(1);
    } else if (!strcmp(cmd, "reset")) {
        write_file("state", "stop\n", 5);
        atomic_store(&rt.want, PLC_STOP);
        atomic_store(&rt.want_reset, 1);
        if (!wait_state(PLC_STOP)) snprintf(out, n, "error the scan does not respond\n");
    } else if (!strcmp(cmd, "clearstats")) {
        atomic_store(&rt.clear_stats, 1);
    } else if (!strcmp(cmd, "apply")) {
        char path[256];
        snprintf(path, sizeof(path), "%s/applied.img", dir());
        if (rt_apply(path, err, sizeof(err)) != 0) snprintf(out, n, "error %s\n", err);
    } else {
        snprintf(out, n, "error unknown command\n");
    }
}

int rt_control(void)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", sock_path());
    unlink(a.sun_path);
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    mode_t um = umask(0177);
    if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 4) != 0) perror("[PLC] control socket");
    umask(um);
    int64_t next = rt_now_ns() + RETAIN_PERIOD_MS * 1000000LL;
    while (!rt_quit) {
        struct pollfd p = { .fd = ls, .events = POLLIN };
        if (poll(&p, 1, 500) > 0) {
            int c = accept4(ls, NULL, NULL, SOCK_CLOEXEC);
            struct timeval tv = { .tv_sec = 2 };
            char cmd[64], out[200];
            if (c >= 0) {
                setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                ssize_t k = recv(c, cmd, sizeof(cmd) - 1, 0);
                if (k > 0) {
                    cmd[k] = '\0';
                    cmd[strcspn(cmd, "\r\n")] = '\0';
                    command(cmd, out, sizeof(out));
                    (void)!send(c, out, strlen(out), MSG_NOSIGNAL);
                }
                close(c);
            }
        }
        if (rt_now_ns() >= next) {
            retain_tick();
            next = rt_now_ns() + RETAIN_PERIOD_MS * 1000000LL;
        }
    }
    close(ls);
    unlink(a.sun_path);
    return 0;
}

void rt_final_save(void);
void rt_final_save(void)                          /* the scan thread has ended */
{
    rt_prog_t *p = atomic_load(&rt.cur);
    if (has_retain(p)) retain_save(p, p->x.cell);
}
