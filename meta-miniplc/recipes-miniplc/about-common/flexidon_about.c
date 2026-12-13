/* flexidon_about --- see flexidon_about.h. */
#include "flexidon_about.h"

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <unistd.h>

const fxa_credit_t fxa_credits[] = {
    { "LVGL",       "9.4",    "MIT",                   "display" },
    { "civetweb",   "1.12",   "MIT",                   "REST server" },
    { "json-c",     "0.15",   "MIT",                   "settings" },
    { "libmodbus",  "3.1.7",  "LGPL-2.1+",             "Modbus poller" },
    { "Mosquitto",  "2.0.20", "EPL-2.0 or EDL-1.0",    "MQTT" },
    { "Gurux DLMS", "",       "GPL-2.0",               "DLMS poller only" },
    { "React",      "18",     "MIT",                   "web pages" },
    { "Bootstrap",  "5.3",    "MIT",                   "web pages" },
};
const int fxa_n_credits = (int)(sizeof(fxa_credits) / sizeof(fxa_credits[0]));

static void path(char *p, size_t n, const char *root, const char *rel)
{
    snprintf(p, n, "%s%s", root ? root : "", rel);
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
}

/* The first line of a file, trimmed (device tree strings end in NUL). */
static void first_line(const char *file, char *out, size_t n)
{
    out[0] = '\0';
    FILE *f = fopen(file, "r");
    if (!f) return;
    if (fgets(out, (int)n, f)) trim(out);
    fclose(f);
}

/* KEY=value or KEY="value" from a file; false if not there. */
static bool key_value(const char *file, const char *key, char *out, size_t n)
{
    FILE *f = fopen(file, "r");
    if (!f) return false;
    char line[512];
    size_t kl = strlen(key);
    bool found = false;
    while (!found && fgets(line, sizeof(line), f)) {
        if (strncmp(line, key, kl) || line[kl] != '=') continue;
        char *v = line + kl + 1;
        trim(v);
        size_t vl = strlen(v);
        if (vl >= 2 && v[0] == '"' && v[vl - 1] == '"') { v[vl - 1] = '\0'; v++; }
        snprintf(out, n, "%s", v);
        found = true;
    }
    fclose(f);
    return found;
}

/* Pid files are always the real ones (not under ROOT): the processes are real too. */
static bool pid_alive(const char *pidfile)
{
    char s[32];
    first_line(pidfile, s, sizeof(s));
    long pid = strtol(s, NULL, 10);
    if (pid <= 0) return false;
    return kill((pid_t)pid, 0) == 0 || errno == EPERM;
}

static int by_order(const void *a, const void *b)
{
    const fxa_part_t *x = a, *y = b;
    return x->order != y->order ? x->order - y->order : strcmp(x->id, y->id);
}

static void read_parts(const char *root, fxa_info_t *a, const char *built)
{
    char dir[256];
    path(dir, sizeof(dir), root, "/usr/share/flexidon/parts");
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && a->n_parts < FXA_MAX_PARTS) {
        if (e->d_name[0] == '.') continue;
        fxa_part_t *p = &a->parts[a->n_parts];
        memset(p, 0, sizeof(*p));
        char f[512], v[160];
        snprintf(f, sizeof(f), "%s/%s", dir, e->d_name);
        if (!key_value(f, "build", p->build, sizeof(p->build))) continue;
        snprintf(p->id, sizeof(p->id), "%s", e->d_name);
        if (!key_value(f, "name", p->name, sizeof(p->name)) || !p->name[0]) strcpy(p->name, p->id);              /* id (32) fits name (48) */
        key_value(f, "version", p->version, sizeof(p->version));
        p->order = key_value(f, "order", v, sizeof(v)) ? atoi(v) : 90;
        if (key_value(f, "pidfiles", v, sizeof(v))) {
            int up = 0;
            for (char *save = NULL, *t = strtok_r(v, " ", &save); t && p->n_pids < FXA_MAX_PIDS; t = strtok_r(NULL, " ", &save)) {
                p->pid_running[p->n_pids] = pid_alive(t);
                up += p->pid_running[p->n_pids++];
            }
            p->running = !p->n_pids ? FXA_RUN_NONE : up == p->n_pids ? FXA_RUN_YES : up ? FXA_RUN_SOME : FXA_RUN_NO;
        }
        if (built) {                                      /* " id:build " in PARTS */
            char want[80];
            snprintf(want, sizeof(want), " %s:%s ", p->id, p->build);
            p->differs = strstr(built, want) == NULL || (a->version[0] && strcmp(p->version, a->version));
            a->n_differ += p->differs;
        }
        a->n_parts++;
    }
    closedir(d);
    qsort(a->parts, (size_t)a->n_parts, sizeof(a->parts[0]), by_order);
}

const char *fxa_root(void)
{
    const char *r = getenv("FLEXIDON_ROOT");
    return r ? r : "";
}

void fxa_read(const char *root, fxa_info_t *a)
{
    memset(a, 0, sizeof(*a));
    char f[256], built[1024] = " ";

    path(f, sizeof(f), root, "/etc/flexidon-release");
    a->release = key_value(f, "VERSION", a->version, sizeof(a->version));
    if (a->release) {
        key_value(f, "PRODUCT", a->product, sizeof(a->product));
        key_value(f, "BUILD_TIME", a->build_time, sizeof(a->build_time));
        key_value(f, "COMMIT", a->commit, sizeof(a->commit));
        char parts[1000] = "";
        key_value(f, "PARTS", parts, sizeof(parts));
        snprintf(built, sizeof(built), " %s ", parts);
    }
    if (!a->product[0]) snprintf(a->product, sizeof(a->product), "FlexiDon iX");

    read_parts(root, a, a->release ? built : NULL);
    if (a->release) {                                     /* a part that was built but is gone */
        for (char *save = NULL, *t = strtok_r(built, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
            char id[40];
            snprintf(id, sizeof(id), "%.*s", (int)(strchr(t, ':') ? strchr(t, ':') - t : (long)strlen(t)), t);
            bool there = false;
            for (int i = 0; i < a->n_parts; i++) there |= !strcmp(a->parts[i].id, id);
            a->n_differ += !there;
        }
    } else {                                              /* no release file: the parts' own version */
        for (int i = 0; i < a->n_parts && !a->version[0]; i++) snprintf(a->version, sizeof(a->version), "%s", a->parts[i].version);
    }

    struct utsname u;
    if (uname(&u) == 0) {
        snprintf(a->kernel, sizeof(a->kernel), "%s", u.release);
        a->realtime = strstr(u.version, "PREEMPT_RT") != NULL;
        snprintf(a->hostname, sizeof(a->hostname), "%s", u.nodename);
    }
    path(f, sizeof(f), root, "/etc/os-release");
    if (!key_value(f, "PRETTY_NAME", a->os, sizeof(a->os))) {
        path(f, sizeof(f), root, "/usr/lib/os-release");
        key_value(f, "PRETTY_NAME", a->os, sizeof(a->os));
    }
    path(f, sizeof(f), root, "/proc/device-tree/model");
    first_line(f, a->model, sizeof(a->model));
    path(f, sizeof(f), root, "/proc/cpuinfo");
    char s[64] = "";
    FILE *c = fopen(f, "r");
    if (c) {
        char line[256];
        while (fgets(line, sizeof(line), c))
            if (!strncmp(line, "Serial", 6) && strchr(line, ':')) {
                snprintf(s, sizeof(s), "%s", strchr(line, ':') + 1);
                break;
            }
        fclose(c);
    }
    trim(s);
    char *sp = s;
    while (*sp == ' ' || *sp == '\t') sp++;
    snprintf(a->serial, sizeof(a->serial), "%s", sp);
    path(f, sizeof(f), root, "/sys/class/net/eth0/address");
    first_line(f, a->mac, sizeof(a->mac));
}
