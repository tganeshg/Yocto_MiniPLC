/*
 * flexidon-net --- applies the network settings (flexidon_net.h); the only program that
 * brings interfaces up and down. plc-firmware and miniplc-hmi save the settings and run:
 *
 *   flexidon-net apply                  apply now, keep (the display; drops a waiting change's timer)
 *   flexidon-net apply --confirm SEC    apply now; undone after SEC seconds unless kept (the web)
 *   flexidon-net keep                   keep the waiting change
 *   flexidon-net undo                   go back to the settings before it, now
 *   flexidon-net boot                   at start (init script): an unkept change is undone first
 *   flexidon-net scan                   Wi-Fi networks in reach, JSON
 *   flexidon-net status                 Wi-Fi and CAN state, JSON
 *
 * Only what changed is restarted: a Wi-Fi change leaves Ethernet (and the web page) alone.
 * Interfaces are brought up and down by flexidon-net-if.
 * Tests: FLEXIDON_ROOT (a folder as /), FLEXIDON_NET_DRYRUN=1 (commands go to
 * ROOT/run/flexidon-net.log), FLEXIDON_NET_IW (a fake iw).
 */
#define _GNU_SOURCE
#include "flexidon_net.h"

#include <json-c/json.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

static const char *R;                  /* root */

static void path(char *p, size_t n, const char *rel) { snprintf(p, n, "%s%s", R, rel); }

static const char *ifscript(void)
{
    const char *s = getenv("FLEXIDON_NET_IF");
    return s && s[0] ? s : "/usr/sbin/flexidon-net-if";
}

static const char *iw(void)
{
    const char *s = getenv("FLEXIDON_NET_IW");
    return s && s[0] ? s : "iw";
}

static void note(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsyslog(LOG_INFO, fmt, ap);
    va_end(ap);
}

/* Runs a command (values in it were checked by fxn_check), or logs it in a dry run. */
static int run(const char *fmt, ...)
{
    char cmd[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    if (getenv("FLEXIDON_NET_DRYRUN")) {
        char p[300];
        path(p, sizeof(p), "/run/flexidon-net.log");
        FILE *f = fopen(p, "a");
        if (f) { fprintf(f, "%s\n", cmd); fclose(f); }
        return 0;
    }
    int r = system(cmd);
    return r == 0 ? 0 : -1;
}

/* ---- what changed ------------------------------------------------------------------- */

static unsigned long hash(const char *s)
{
    unsigned long h = 5381;
    for (; *s; s++) h = h * 33 + (unsigned char)*s;
    return h;
}

typedef struct { unsigned long eth, wifi, host; } sums_t;

static sums_t sums_of(const fxn_config_t *c)
{
    sums_t s;
    struct json_object *o = fxn_to_json(c, true), *eth, *w;
    json_object_object_get_ex(o, "ethernet", &eth);
    json_object_object_get_ex(o, "wifi", &w);
    char tmp[64];
    s.eth = hash(json_object_to_json_string(eth));
    snprintf(tmp, sizeof(tmp), "|%d", c->eth.dhcp);      /* who owns DNS: Wi-Fi's DHCP depends on it */
    s.wifi = hash(json_object_to_json_string(w)) ^ hash(tmp);
    s.host = hash(c->hostname);
    json_object_put(o);
    return s;
}

static bool sums_read(sums_t *s)
{
    char p[300];
    path(p, sizeof(p), "/run/flexidon-net.applied");
    FILE *f = fopen(p, "r");
    if (!f) return false;
    bool ok = fscanf(f, "eth=%lx wifi=%lx host=%lx", &s->eth, &s->wifi, &s->host) == 3;
    fclose(f);
    return ok;
}

static void sums_write(const sums_t *s)
{
    char p[300];
    path(p, sizeof(p), "/run");
    mkdir(p, 0755);
    path(p, sizeof(p), "/run/flexidon-net.applied");
    FILE *f = fopen(p, "w");
    if (f) { fprintf(f, "eth=%lx wifi=%lx host=%lx\n", s->eth, s->wifi, s->host); fclose(f); }
}

static int lock_fd = -1;

static void lock(void)
{
    char p[300];
    path(p, sizeof(p), "/run");
    mkdir(p, 0755);
    path(p, sizeof(p), "/run/flexidon-net.lock");
    lock_fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock_fd >= 0) (void)flock(lock_fd, LOCK_EX);
}

static void unlock(void)
{
    if (lock_fd >= 0) close(lock_fd);
    lock_fd = -1;
}

/* Writes the system files and restarts what changed (everything if all). */
static int apply_now(bool all)
{
    fxn_config_t c;
    sums_t old, now;
    lock();
    fxn_load(R, &c);
    int r = fxn_write_system(R, &c);
    now = sums_of(&c);
    bool known = sums_read(&old);
    if (all || !known || old.host != now.host) run("hostname %s", c.hostname);
    if (all || !known || old.eth != now.eth) r |= run("%s restart eth0", ifscript());
    if (all || !known || old.wifi != now.wifi) r |= run("%s restart wlan0", ifscript());
    sums_write(&now);
    unlock();
    note("network settings applied");
    return r;
}

/* ---- safe apply ----------------------------------------------------------------------- */

static void unlink_rel(const char *rel)
{
    char p[300];
    path(p, sizeof(p), rel);
    unlink(p);
}

static long pending_pid(void)
{
    char p[300], line[64];
    long pid = -1;
    path(p, sizeof(p), FXN_PENDING);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, "pid=", 4)) pid = atol(line + 4);
    fclose(f);
    return pid;
}

/* The settings before the waiting change come back. */
static int restore(void)
{
    char a[300], b[300];
    path(a, sizeof(a), FXN_PREV);
    path(b, sizeof(b), FXN_CONF);
    int r = access(a, F_OK) == 0 ? rename(a, b) : 0;
    unlink_rel(FXN_PENDING);
    return r;
}

static int cmd_apply_confirm(int sec)
{
    int fds[2];
    if (sec < 5 || sec > 600 || pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid > 0) {                                  /* parent: return once the deadline is set */
        char x;
        close(fds[1]);
        ssize_t got = read(fds[0], &x, 1);
        close(fds[0]);
        return got == 1 ? 0 : -1;
    }
    close(fds[0]);
    setsid();
    signal(SIGHUP, SIG_IGN);
    char p[300], t[320];
    path(p, sizeof(p), FXN_PENDING);
    snprintf(t, sizeof(t), "%s.tmp", p);
    long deadline = (long)time(NULL) + sec;
    FILE *f = fopen(t, "w");
    if (f) { fprintf(f, "deadline=%ld\npid=%ld\n", deadline, (long)getpid()); fclose(f); rename(t, p); }
    if (write(fds[1], "x", 1) != 1) { /* parent gone: go on */ }
    close(fds[1]);
    int nul = open("/dev/null", O_RDWR);
    if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); if (nul > 2) close(nul); }

    sleep(1);                                       /* let the web page get its answer first */
    apply_now(false);
    while ((long)time(NULL) < deadline) {
        sleep(1);
        if (pending_pid() != (long)getpid()) _exit(0);   /* kept, undone, or a newer change */
    }
    lock();
    bool mine = pending_pid() == (long)getpid();
    if (mine) restore();
    unlock();
    if (mine) {
        note("network change not kept within %d s: going back", sec);
        apply_now(false);
    }
    _exit(0);
}

/* ---- scan, status ---------------------------------------------------------------------- */

static bool exists(const char *rel)
{
    char p[300];
    path(p, sizeof(p), rel);
    return access(p, F_OK) == 0;
}

static void sys_line(const char *rel, char *out, size_t n)
{
    char p[300];
    out[0] = '\0';
    path(p, sizeof(p), rel);
    FILE *f = fopen(p, "r");
    if (!f) return;
    if (fgets(out, (int)n, f)) out[strcspn(out, "\n")] = '\0';
    fclose(f);
}

/* iw prints odd bytes of a name as \xNN */
static void unescape(const char *s, char *out, size_t n)
{
    size_t k = 0;
    while (*s && k + 1 < n) {
        unsigned v;
        if (s[0] == '\\' && s[1] == 'x' && sscanf(s + 2, "%2x", &v) == 1) { out[k++] = (char)v; s += 4; }
        else out[k++] = *s++;
    }
    out[k] = '\0';
}

typedef struct { char ssid[33]; int signal; char sec[8]; int freq; } net_t;

static void finish(net_t *cur, bool rsn, bool sae, bool psk, bool wpa, bool privacy)
{
    const char *s = rsn ? (sae && !psk ? "wpa3" : "wpa2") : wpa ? "wpa" : privacy ? "wep" : "open";
    snprintf(cur->sec, sizeof(cur->sec), "%s", s);
}

static int by_signal(const void *a, const void *b)
{
    return ((const net_t *)b)->signal - ((const net_t *)a)->signal;
}

static int cmd_scan(void)
{
    fxn_config_t c;
    fxn_load(R, &c);
    struct json_object *o = json_object_new_object();
    if (!exists("/sys/class/net/wlan0")) {
        json_object_object_add(o, "error", json_object_new_string("No Wi-Fi adapter found."));
        puts(json_object_to_json_string(o));
        json_object_put(o);
        return 1;
    }
    if (c.wifi == FXN_WIFI_HOTSPOT) {
        json_object_object_add(o, "error", json_object_new_string("Networks cannot be searched while the hotspot is on."));
        puts(json_object_to_json_string(o));
        json_object_put(o);
        return 1;
    }
    char flags[32];
    sys_line("/sys/class/net/wlan0/flags", flags, sizeof(flags));
    bool was_down = (strtoul(flags, NULL, 16) & 1) == 0;       /* IFF_UP */
    if (was_down) { run("ip link set wlan0 up"); if (!getenv("FLEXIDON_NET_DRYRUN")) sleep(1); }

    static net_t nets[64];
    int n = 0;
    char cmd[256], line[512];
    snprintf(cmd, sizeof(cmd), "%s dev wlan0 scan 2>&1", iw());
    FILE *p = popen(cmd, "r");
    net_t cur = { .signal = -200 };
    bool in = false, rsn = false, sae = false, psk = false, wpa = false, privacy = false, failed = false;
    while (p && fgets(line, sizeof(line), p)) {
        line[strcspn(line, "\n")] = '\0';
        if (!strncmp(line, "BSS ", 4)) {
            if (in && cur.ssid[0] && n < 64) { finish(&cur, rsn, sae, psk, wpa, privacy); nets[n++] = cur; }
            memset(&cur, 0, sizeof(cur));
            cur.signal = -200;
            in = true;
            rsn = sae = psk = wpa = privacy = false;
            continue;
        }
        if (!in) { if (strstr(line, "failed") || strstr(line, "busy")) failed = true; continue; }
        const char *s = line;
        while (*s == '\t' || *s == ' ') s++;
        float sig;
        if (!strncmp(s, "SSID: ", 6)) unescape(s + 6, cur.ssid, sizeof(cur.ssid));
        else if (sscanf(s, "signal: %f dBm", &sig) == 1) cur.signal = (int)sig;
        else if (!strncmp(s, "freq: ", 6)) cur.freq = atoi(s + 6);
        else if (!strncmp(s, "RSN:", 4)) rsn = true;
        else if (!strncmp(s, "WPA:", 4)) wpa = true;
        else if (!strncmp(s, "capability:", 11) && strstr(s, "Privacy")) privacy = true;
        else if (strstr(s, "Authentication suites:")) { if (strstr(s, "SAE")) sae = true; if (strstr(s, "PSK")) psk = true; }
    }
    if (in && cur.ssid[0] && n < 64) { finish(&cur, rsn, sae, psk, wpa, privacy); nets[n++] = cur; }
    if (p) pclose(p);
    if (was_down && c.wifi == FXN_WIFI_OFF) run("ip link set wlan0 down");

    qsort(nets, (size_t)n, sizeof(nets[0]), by_signal);
    struct json_object *arr = json_object_new_array();
    for (int i = 0; i < n; i++) {
        bool dup = false;
        for (int k = 0; k < i; k++) if (!strcmp(nets[k].ssid, nets[i].ssid)) dup = true;
        if (dup) continue;
        struct json_object *e = json_object_new_object();
        json_object_object_add(e, "ssid", json_object_new_string(nets[i].ssid));
        json_object_object_add(e, "signal", json_object_new_int(nets[i].signal));
        json_object_object_add(e, "security", json_object_new_string(nets[i].sec));
        json_object_object_add(e, "freq", json_object_new_int(nets[i].freq));
        json_object_array_add(arr, e);
    }
    json_object_object_add(o, "networks", arr);
    if (!n && failed) json_object_object_add(o, "error", json_object_new_string("The Wi-Fi adapter is busy; try again."));
    puts(json_object_to_json_string(o));
    json_object_put(o);
    return 0;
}

static int cmd_status(void)
{
    fxn_config_t c;
    fxn_load(R, &c);
    struct json_object *o = json_object_new_object(), *w = json_object_new_object();
    bool present = exists("/sys/class/net/wlan0");
    const char *role = c.wifi == FXN_WIFI_CLIENT ? "client" : c.wifi == FXN_WIFI_HOTSPOT ? "hotspot" : "off";
    json_object_object_add(w, "present", json_object_new_boolean(present));
    json_object_object_add(w, "role", json_object_new_string(role));
    const char *state = "off";
    char ssid[33] = "", cmd[256], line[256];
    int signal = 0, clients = 0;
    if (present && c.wifi == FXN_WIFI_CLIENT) {
        state = "connecting";
        snprintf(cmd, sizeof(cmd), "%s dev wlan0 link 2>/dev/null", iw());
        FILE *p = popen(cmd, "r");
        while (p && fgets(line, sizeof(line), p)) {
            line[strcspn(line, "\n")] = '\0';
            const char *s = line;
            while (*s == '\t' || *s == ' ') s++;
            float sig;
            if (!strncmp(s, "Connected to", 12)) state = "connected";
            else if (!strncmp(s, "SSID: ", 6)) unescape(s + 6, ssid, sizeof(ssid));
            else if (sscanf(s, "signal: %f dBm", &sig) == 1) signal = (int)sig;
        }
        if (p) pclose(p);
    } else if (present && c.wifi == FXN_WIFI_HOTSPOT) {
        state = "starting";
        snprintf(cmd, sizeof(cmd), "%s dev wlan0 info 2>/dev/null", iw());
        FILE *p = popen(cmd, "r");
        while (p && fgets(line, sizeof(line), p)) {
            const char *s = line;
            while (*s == '\t' || *s == ' ') s++;
            if (!strncmp(s, "type AP", 7)) state = "hotspot";
        }
        if (p) pclose(p);
        snprintf(ssid, sizeof(ssid), "%s", c.ap_ssid);
        snprintf(cmd, sizeof(cmd), "%s dev wlan0 station dump 2>/dev/null", iw());
        p = popen(cmd, "r");
        while (p && fgets(line, sizeof(line), p)) if (!strncmp(line, "Station ", 8)) clients++;
        if (p) pclose(p);
    }
    json_object_object_add(w, "state", json_object_new_string(state));
    json_object_object_add(w, "ssid", ssid[0] ? json_object_new_string(ssid) : NULL);
    json_object_object_add(w, "signal", signal ? json_object_new_int(signal) : NULL);
    json_object_object_add(w, "clients", c.wifi == FXN_WIFI_HOTSPOT ? json_object_new_int(clients) : NULL);
    json_object_object_add(o, "wifi", w);

    struct json_object *can = json_object_new_array();
    char d[300];
    path(d, sizeof(d), "/sys/class/net");
    DIR *dd = opendir(d);
    struct dirent *de;
    while (dd && (de = readdir(dd))) {
        if (strncmp(de->d_name, "can", 3) || strlen(de->d_name) > 15) continue;
        char rel[300], op[32];
        snprintf(rel, sizeof(rel), "/sys/class/net/%.15s/operstate", de->d_name);
        sys_line(rel, op, sizeof(op));
        struct json_object *e = json_object_new_object();
        json_object_object_add(e, "name", json_object_new_string(de->d_name));
        json_object_object_add(e, "state", json_object_new_string(op[0] ? op : "unknown"));
        json_object_array_add(can, e);
    }
    if (dd) closedir(dd);
    json_object_object_add(o, "can", can);
    json_object_object_add(o, "pendingSeconds", fxn_pending_left(R) >= 0 ? json_object_new_int64(fxn_pending_left(R)) : NULL);
    puts(json_object_to_json_string(o));
    json_object_put(o);
    return 0;
}

/* ---- boot ------------------------------------------------------------------------------- */

static void slurp(const char *rel, char *out, size_t n)
{
    char p[300];
    out[0] = '\0';
    path(p, sizeof(p), rel);
    FILE *f = fopen(p, "r");
    if (!f) return;
    size_t k = fread(out, 1, n - 1, f);
    out[k] = '\0';
    fclose(f);
}

static int cmd_boot(void)
{
    static char before[4096], after[4096];
    if (fxn_pending_left(R) >= 0) {
        note("network change was not kept before the restart: going back");
        restore();
    }
    fxn_config_t c;
    fxn_load(R, &c);
    slurp("/etc/network/interfaces", before, sizeof(before));
    int r = fxn_write_system(R, &c);
    slurp("/etc/network/interfaces", after, sizeof(after));
    run("hostname %s", c.hostname);
    /* networking (ifup -a) ran before us with the old file */
    if (strcmp(before, after) != 0) r |= run("%s restart eth0", ifscript());
    r |= run("%s up wlan0", ifscript());
    sums_t s = sums_of(&c);
    sums_write(&s);
    return r;
}

int main(int argc, char **argv)
{
    R = fxn_root();
    openlog("flexidon-net", LOG_PID, LOG_DAEMON);
    const char *cmd = argc > 1 ? argv[1] : "";
    if (!strcmp(cmd, "apply")) {
        if (argc > 3 && !strcmp(argv[2], "--confirm")) return cmd_apply_confirm(atoi(argv[3])) ? 1 : 0;
        lock();
        if (fxn_pending_left(R) >= 0) { unlink_rel(FXN_PENDING); unlink_rel(FXN_PREV); }   /* kept as it is now */
        unlock();
        return apply_now(false) ? 1 : 0;
    }
    if (!strcmp(cmd, "keep")) {
        lock();
        bool was = fxn_pending_left(R) >= 0;
        unlink_rel(FXN_PENDING);
        unlink_rel(FXN_PREV);
        unlock();
        if (was) note("network change kept");
        return 0;
    }
    if (!strcmp(cmd, "undo")) {
        lock();
        bool was = fxn_pending_left(R) >= 0;
        if (was) restore();
        unlock();
        return was ? (apply_now(false) ? 1 : 0) : 0;
    }
    if (!strcmp(cmd, "boot")) return cmd_boot() ? 1 : 0;
    if (!strcmp(cmd, "scan")) return cmd_scan();
    if (!strcmp(cmd, "status")) return cmd_status();
    fprintf(stderr, "usage: flexidon-net apply [--confirm SEC] | keep | undo | boot | scan | status\n");
    return 2;
}
