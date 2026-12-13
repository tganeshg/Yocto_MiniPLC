/* The device's network settings: see flexidon_net.h. */
#define _GNU_SOURCE
#include "flexidon_net.h"

#include <json-c/json.h>

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

const char *fxn_root(void)
{
    const char *r = getenv("FLEXIDON_ROOT");
    return r ? r : "";
}

const char *fxn_cli(void)
{
    const char *c = getenv("FLEXIDON_NET_CLI");
    return c && c[0] ? c : FXN_CLI;
}

static void path(char *p, size_t n, const char *root, const char *rel)
{
    snprintf(p, n, "%s%s", root ? root : "", rel);
}

static void copy(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src ? src : "");
}

/* ---- addresses -------------------------------------------------------------- */

static bool ip4(const char *s, uint32_t *out)
{
    struct in_addr a;
    if (!s || !s[0] || inet_pton(AF_INET, s, &a) != 1) return false;
    if (out) *out = ntohl(a.s_addr);
    return true;
}

int fxn_prefix(const char *netmask)
{
    uint32_t m;
    if (!ip4(netmask, &m)) return -1;
    int n = __builtin_popcount(m);
    uint32_t want = n ? 0xffffffffu << (32 - n) : 0;
    return m == want ? n : -1;
}

/* ---- defaults, old file --------------------------------------------------------- */

static void first_line(const char *file, char *out, size_t n)
{
    out[0] = '\0';
    FILE *f = fopen(file, "r");
    if (!f) return;
    if (fgets(out, (int)n, f)) out[strcspn(out, "\r\n")] = '\0';
    fclose(f);
}

void fxn_defaults(const char *root, fxn_config_t *c)
{
    char p[256], line[256], serial[32] = "";
    memset(c, 0, sizeof(*c));
    c->eth.dhcp = c->wip.dhcp = true;
    c->wifi = FXN_WIFI_OFF;
    copy(c->country, sizeof(c->country), "IN");
    c->ap_channel = 6;
    path(p, sizeof(p), root, "/etc/hostname");
    first_line(p, c->hostname, sizeof(c->hostname));
    if (!c->hostname[0]) copy(c->hostname, sizeof(c->hostname), "flexidon");
    path(p, sizeof(p), root, "/proc/cpuinfo");
    FILE *f = fopen(p, "r");
    while (f && fgets(line, sizeof(line), f))
        if (!strncmp(line, "Serial", 6) && strchr(line, ':')) {
            char *s = strchr(line, ':') + 1;
            while (*s == ' ' || *s == '\t') s++;
            s[strcspn(s, "\r\n")] = '\0';
            copy(serial, sizeof(serial), s);
        }
    if (f) fclose(f);
    size_t sl = strlen(serial);
    char tail[5] = "0000";
    if (sl >= 4) memcpy(tail, serial + sl - 4, 4);
    for (int i = 0; i < 4; i++) tail[i] = (char)toupper((unsigned char)tail[i]);
    snprintf(c->ap_ssid, sizeof(c->ap_ssid), "FlexiDon-%s", tail);
}

/* The display's old key=value file (Ethernet only). */
static bool load_old(const char *root, fxn_config_t *c)
{
    char p[256], line[256];
    path(p, sizeof(p), root, FXN_OLD_CONF);
    FILE *f = fopen(p, "r");
    if (!f) return false;
    char mode[16] = "dhcp";
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "mode")) copy(mode, sizeof(mode), v);
        else if (!strcmp(k, "address")) copy(c->eth.address, sizeof(c->eth.address), v);
        else if (!strcmp(k, "netmask")) copy(c->eth.netmask, sizeof(c->eth.netmask), v);
        else if (!strcmp(k, "gateway")) copy(c->eth.gateway, sizeof(c->eth.gateway), v);
        else if (!strcmp(k, "dns1")) copy(c->eth.dns1, sizeof(c->eth.dns1), v);
        else if (!strcmp(k, "dns2")) copy(c->eth.dns2, sizeof(c->eth.dns2), v);
    }
    fclose(f);
    c->eth.dhcp = strcmp(mode, "static") != 0 || !ip4(c->eth.address, NULL);
    return true;
}

/* ---- JSON ----------------------------------------------------------------------- */

static struct json_object *ip_json(const fxn_ip_t *ip)
{
    struct json_object *o = json_object_new_object(), *dns = json_object_new_array();
    json_object_object_add(o, "mode", json_object_new_string(ip->dhcp ? "dhcp" : "static"));
    json_object_object_add(o, "address", json_object_new_string(ip->address));
    json_object_object_add(o, "netmask", json_object_new_string(ip->netmask));
    json_object_object_add(o, "gateway", json_object_new_string(ip->gateway));
    if (ip->dns1[0]) json_object_array_add(dns, json_object_new_string(ip->dns1));
    if (ip->dns2[0]) json_object_array_add(dns, json_object_new_string(ip->dns2));
    json_object_object_add(o, "dns", dns);
    return o;
}

static const char *role_name(fxn_wifi_t w)
{
    return w == FXN_WIFI_CLIENT ? "client" : w == FXN_WIFI_HOTSPOT ? "hotspot" : "off";
}

struct json_object *fxn_to_json(const fxn_config_t *c, bool secrets)
{
    struct json_object *o = json_object_new_object(), *w = json_object_new_object();
    json_object_object_add(o, "hostname", json_object_new_string(c->hostname));
    json_object_object_add(o, "ethernet", ip_json(&c->eth));

    json_object_object_add(w, "role", json_object_new_string(role_name(c->wifi)));
    json_object_object_add(w, "country", json_object_new_string(c->country));
    struct json_object *cl = ip_json(&c->wip);
    json_object_object_add(cl, "ssid", json_object_new_string(c->ssid));
    json_object_object_add(cl, "security", json_object_new_string(c->open ? "open" : "wpa2"));
    json_object_object_add(cl, "hidden", json_object_new_boolean(c->hidden));
    if (secrets) json_object_object_add(cl, "password", json_object_new_string(c->psk));
    else json_object_object_add(cl, "passwordSet", json_object_new_boolean(c->psk[0] != '\0'));
    json_object_object_add(w, "client", cl);

    struct json_object *ap = json_object_new_object();
    json_object_object_add(ap, "ssid", json_object_new_string(c->ap_ssid));
    if (secrets) json_object_object_add(ap, "password", json_object_new_string(c->ap_psk));
    else json_object_object_add(ap, "passwordSet", json_object_new_boolean(c->ap_psk[0] != '\0'));
    json_object_object_add(ap, "channel", json_object_new_int(c->ap_channel));
    json_object_object_add(ap, "address", json_object_new_string(FXN_AP_ADDRESS));
    json_object_object_add(w, "hotspot", ap);
    json_object_object_add(o, "wifi", w);
    return o;
}

/* String member: copied if present and a string (too long: error). */
static int get_str(struct json_object *o, const char *key, char *dst, size_t n, const char *what, char *err, size_t en)
{
    struct json_object *v;
    if (!o || !json_object_object_get_ex(o, key, &v) || json_object_is_type(v, json_type_null)) return 0;
    if (!json_object_is_type(v, json_type_string)) {
        snprintf(err, en, "%s must be text.", what);
        return -1;
    }
    const char *s = json_object_get_string(v);
    if (strlen(s) >= n) {
        snprintf(err, en, "%s is too long.", what);
        return -1;
    }
    copy(dst, n, s);
    return 0;
}

static void trim(char *s)
{
    size_t n = strlen(s), i = 0;
    while (i < n && isspace((unsigned char)s[i])) i++;
    memmove(s, s + i, n - i + 1);
    n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

static int ip_from(struct json_object *o, fxn_ip_t *ip, const char *who, char *err, size_t n)
{
    char mode[16] = "", what[64];
    if (!o) return 0;
    snprintf(what, sizeof(what), "%s: the address mode", who);
    if (get_str(o, "mode", mode, sizeof(mode), what, err, n)) return -1;
    if (mode[0]) {
        if (strcmp(mode, "dhcp") && strcmp(mode, "static")) {
            snprintf(err, n, "%s: the address must be automatic or fixed.", who);
            return -1;
        }
        ip->dhcp = !strcmp(mode, "dhcp");
    }
    struct { const char *k; char *d; } f[] = {
        { "address", ip->address }, { "netmask", ip->netmask }, { "gateway", ip->gateway } };
    for (size_t i = 0; i < 3; i++) {
        snprintf(what, sizeof(what), "%s: the %s", who, f[i].k);
        if (get_str(o, f[i].k, f[i].d, 16, what, err, n)) return -1;
        trim(f[i].d);
    }
    struct json_object *dns;
    if (json_object_object_get_ex(o, "dns", &dns) && json_object_is_type(dns, json_type_array)) {
        size_t k = json_object_array_length(dns);
        if (k > 2) {
            snprintf(err, n, "%s: at most two DNS servers.", who);
            return -1;
        }
        ip->dns1[0] = ip->dns2[0] = '\0';
        for (size_t i = 0; i < k; i++) {
            const char *s = json_object_get_string(json_object_array_get_idx(dns, i));
            if (!s || strlen(s) >= 16) {
                snprintf(err, n, "%s: DNS server %zu is not an address.", who, i + 1);
                return -1;
            }
            char t[16];
            copy(t, sizeof(t), s);
            trim(t);
            if (!t[0]) continue;
            copy(ip->dns1[0] ? ip->dns2 : ip->dns1, 16, t);
        }
    }
    return 0;
}

int fxn_from_json(struct json_object *o, const fxn_config_t *base, fxn_config_t *out, char *err, size_t n)
{
    fxn_config_t c = *base;
    struct json_object *eth = NULL, *w = NULL, *cl = NULL, *ap = NULL, *v;
    err[0] = '\0';
    if (!o || !json_object_is_type(o, json_type_object)) {
        snprintf(err, n, "The settings must be a JSON object.");
        return -1;
    }
    if (get_str(o, "hostname", c.hostname, sizeof(c.hostname), "The device name", err, n)) return -1;
    trim(c.hostname);
    json_object_object_get_ex(o, "ethernet", &eth);
    if (ip_from(eth, &c.eth, "Ethernet", err, n)) return -1;

    if (json_object_object_get_ex(o, "wifi", &w)) {
        char role[16] = "";
        if (get_str(w, "role", role, sizeof(role), "Wi-Fi: the use", err, n)) return -1;
        if (role[0]) {
            if (!strcmp(role, "off")) c.wifi = FXN_WIFI_OFF;
            else if (!strcmp(role, "client")) c.wifi = FXN_WIFI_CLIENT;
            else if (!strcmp(role, "hotspot")) c.wifi = FXN_WIFI_HOTSPOT;
            else { snprintf(err, n, "Wi-Fi must be off, connected to a network, or a hotspot."); return -1; }
        }
        if (get_str(w, "country", c.country, sizeof(c.country), "Wi-Fi: the country", err, n)) return -1;
        json_object_object_get_ex(w, "client", &cl);
        json_object_object_get_ex(w, "hotspot", &ap);
    }
    if (cl) {
        char ssid[33] = "", sec[16] = "", pw[65] = "";
        bool had_ssid = json_object_object_get_ex(cl, "ssid", &v);
        if (get_str(cl, "ssid", ssid, sizeof(ssid), "Wi-Fi: the network name", err, n)) return -1;
        if (get_str(cl, "security", sec, sizeof(sec), "Wi-Fi: the security", err, n)) return -1;
        if (get_str(cl, "password", pw, sizeof(pw), "Wi-Fi: the password", err, n)) return -1;
        if (had_ssid) {
            if (strcmp(ssid, c.ssid) != 0 && !pw[0]) c.psk[0] = '\0';   /* another network: not its password */
            copy(c.ssid, sizeof(c.ssid), ssid);
        }
        if (sec[0]) {
            if (strcmp(sec, "open") && strcmp(sec, "wpa2")) { snprintf(err, n, "Wi-Fi: the security must be open or WPA2."); return -1; }
            c.open = !strcmp(sec, "open");
        }
        if (pw[0]) copy(c.psk, sizeof(c.psk), pw);
        if (c.open) c.psk[0] = '\0';
        if (json_object_object_get_ex(cl, "hidden", &v)) c.hidden = json_object_get_boolean(v);
        if (ip_from(cl, &c.wip, "Wi-Fi", err, n)) return -1;
    }
    if (ap) {
        char pw[65] = "";
        if (get_str(ap, "ssid", c.ap_ssid, sizeof(c.ap_ssid), "Hotspot: the network name", err, n)) return -1;
        if (get_str(ap, "password", pw, sizeof(pw), "Hotspot: the password", err, n)) return -1;
        if (pw[0]) copy(c.ap_psk, sizeof(c.ap_psk), pw);
        if (json_object_object_get_ex(ap, "channel", &v)) c.ap_channel = json_object_get_int(v);
    }
    if (fxn_check(&c, err, n)) return -1;
    *out = c;
    return 0;
}

/* ---- checks ------------------------------------------------------------------------ */

static int fail(char *err, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
    return -1;
}

static int check_ip(const fxn_ip_t *ip, const char *who, char *err, size_t n)
{
    uint32_t a, m, g, d;
    if (ip->dhcp) return 0;
    if (!ip4(ip->address, &a)) return fail(err, n, "%s: \"%s\" is not an IP address.", who, ip->address);
    int p = fxn_prefix(ip->netmask);
    if (p < 8 || p > 30) return fail(err, n, "%s: \"%s\" is not a usable subnet mask.", who, ip->netmask);
    m = 0xffffffffu << (32 - p);
    if ((a & ~m) == 0 || (a & ~m) == ~m) return fail(err, n, "%s: %s is not a device address in that network.", who, ip->address);
    if ((a >> 24) == 0 || (a >> 24) == 127 || (a >> 24) >= 224) return fail(err, n, "%s: %s cannot be used.", who, ip->address);
    if (ip->gateway[0]) {
        if (!ip4(ip->gateway, &g)) return fail(err, n, "%s: the gateway \"%s\" is not an IP address.", who, ip->gateway);
        if ((g & m) != (a & m) || g == a) return fail(err, n, "%s: the gateway %s is not in the network of %s / %s.", who, ip->gateway, ip->address, ip->netmask);
    }
    const char *dns[2] = { ip->dns1, ip->dns2 };
    for (int i = 0; i < 2; i++)
        if (dns[i][0] && !ip4(dns[i], &d)) return fail(err, n, "%s: DNS server \"%s\" is not an IP address.", who, dns[i]);
    return 0;
}

static bool printable(const char *s)
{
    for (; *s; s++) if ((unsigned char)*s < 0x20 || (unsigned char)*s == 0x7f) return false;
    return true;
}

static int check_psk(const char *psk, const char *who, char *err, size_t n)
{
    size_t l = strlen(psk);
    if (l == 64) {
        for (size_t i = 0; i < 64; i++) if (!isxdigit((unsigned char)psk[i])) return fail(err, n, "%s: a 64-character password must be hex digits.", who);
        return 0;
    }
    if (l < 8 || l > 63) return fail(err, n, "%s: the password must have 8 to 63 characters.", who);
    for (const char *p = psk; *p; p++)
        if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7e) return fail(err, n, "%s: the password can only have letters, digits and symbols.", who);
    return 0;
}

static bool same_net(const fxn_ip_t *x, const char *addr, const char *mask)
{
    uint32_t a, b;
    int p1 = fxn_prefix(x->netmask), p2 = fxn_prefix(mask);
    if (x->dhcp || !ip4(x->address, &a) || !ip4(addr, &b) || p1 < 0 || p2 < 0) return false;
    int p = p1 < p2 ? p1 : p2;
    uint32_t m = p ? 0xffffffffu << (32 - p) : 0;
    return (a & m) == (b & m);
}

int fxn_check(const fxn_config_t *c, char *err, size_t n)
{
    size_t hl = strlen(c->hostname);
    if (hl < 1 || hl > 63 || c->hostname[0] == '-' || c->hostname[hl - 1] == '-')
        return fail(err, n, "The device name must have 1 to 63 letters, digits or dashes, not starting or ending with a dash.");
    for (const char *p = c->hostname; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '-')
            return fail(err, n, "The device name can only have letters, digits and dashes.");
    if (check_ip(&c->eth, "Ethernet", err, n)) return -1;
    if (strlen(c->country) != 2 || !isupper((unsigned char)c->country[0]) || !isupper((unsigned char)c->country[1]))
        return fail(err, n, "Wi-Fi: the country must be a two-letter code such as IN.");
    if (c->wifi == FXN_WIFI_CLIENT) {
        if (!c->ssid[0]) return fail(err, n, "Wi-Fi: choose the network to connect to.");
        if (!printable(c->ssid)) return fail(err, n, "Wi-Fi: the network name has characters that cannot be used.");
        if (!c->open) {
            if (!c->psk[0]) return fail(err, n, "Wi-Fi: enter the password of %s.", c->ssid);
            if (check_psk(c->psk, "Wi-Fi", err, n)) return -1;
        }
        if (check_ip(&c->wip, "Wi-Fi", err, n)) return -1;
        if (!c->eth.dhcp && same_net(&c->wip, c->eth.address, c->eth.netmask))
            return fail(err, n, "Wi-Fi and Ethernet cannot have fixed addresses in the same network.");
    }
    if (c->wifi == FXN_WIFI_HOTSPOT) {
        if (!c->ap_ssid[0] || !printable(c->ap_ssid)) return fail(err, n, "Hotspot: give the network a name.");
        if (!c->ap_psk[0]) return fail(err, n, "Hotspot: set a password (8 to 63 characters).");
        if (check_psk(c->ap_psk, "Hotspot", err, n)) return -1;
        if (c->ap_channel < 1 || c->ap_channel > 13) return fail(err, n, "Hotspot: the channel must be 1 to 13.");
        if (same_net(&c->eth, FXN_AP_ADDRESS, FXN_AP_NETMASK))
            return fail(err, n, "Ethernet uses the hotspot's network 192.168.50.x; choose another Ethernet address.");
    }
    return 0;
}

/* ---- files ---------------------------------------------------------------------------- */

static void parse_ip(struct json_object *o, fxn_ip_t *ip)
{
    char e[8];
    (void)ip_from(o, ip, "", e, sizeof(e));
}

int fxn_load(const char *root, fxn_config_t *c)
{
    char p[256], e[256];
    fxn_defaults(root, c);
    path(p, sizeof(p), root, FXN_CONF);
    struct json_object *o = json_object_from_file(p);
    if (!o) {
        load_old(root, c);
        return 1;
    }
    fxn_config_t t;
    /* lenient: the file was checked when it was written */
    struct json_object *eth = NULL, *w = NULL, *cl = NULL, *ap = NULL, *v;
    if (fxn_from_json(o, c, &t, e, sizeof(e)) == 0) {
        *c = t;
    } else {
        get_str(o, "hostname", c->hostname, sizeof(c->hostname), "", e, sizeof(e));
        if (json_object_object_get_ex(o, "ethernet", &eth)) parse_ip(eth, &c->eth);
        if (json_object_object_get_ex(o, "wifi", &w)) {
            json_object_object_get_ex(w, "client", &cl);
            json_object_object_get_ex(w, "hotspot", &ap);
            get_str(w, "country", c->country, sizeof(c->country), "", e, sizeof(e));
        }
        if (cl) {
            get_str(cl, "ssid", c->ssid, sizeof(c->ssid), "", e, sizeof(e));
            get_str(cl, "password", c->psk, sizeof(c->psk), "", e, sizeof(e));
            parse_ip(cl, &c->wip);
        }
        if (ap) {
            get_str(ap, "ssid", c->ap_ssid, sizeof(c->ap_ssid), "", e, sizeof(e));
            get_str(ap, "password", c->ap_psk, sizeof(c->ap_psk), "", e, sizeof(e));
            if (json_object_object_get_ex(ap, "channel", &v)) c->ap_channel = json_object_get_int(v);
        }
        c->wifi = FXN_WIFI_OFF;                        /* not usable as it is */
    }
    json_object_put(o);
    return 0;
}

/* Writes text to ROOT+rel atomically with mode. */
static int write_file(const char *root, const char *rel, mode_t mode, const char *text)
{
    char p[300], t[320];
    path(p, sizeof(p), root, rel);
    snprintf(t, sizeof(t), "%s.tmp", p);
    int fd = open(t, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) return -1;
    size_t len = strlen(text);
    bool ok = write(fd, text, len) == (ssize_t)len;
    ok = fchmod(fd, mode) == 0 && ok;
    ok = fsync(fd) == 0 && ok;
    close(fd);
    if (!ok || rename(t, p) != 0) {
        unlink(t);
        return -1;
    }
    return 0;
}

static void mkdirs(const char *root, const char *rel)
{
    char p[300];
    path(p, sizeof(p), root, rel);
    for (char *s = p + strlen(root ? root : "") + 1; *s; s++)
        if (*s == '/') { *s = '\0'; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}

int fxn_save(const char *root, const fxn_config_t *c)
{
    mkdirs(root, "/etc/plc");
    struct json_object *o = fxn_to_json(c, true);
    int r = write_file(root, FXN_CONF, 0600, json_object_to_json_string_ext(o, JSON_C_TO_STRING_PRETTY));
    json_object_put(o);
    return r;
}

/* growing text buffer */
typedef struct { char *s; size_t len, cap; } buf_t;

static void bp(buf_t *b, const char *fmt, ...)
{
    va_list ap;
    for (;;) {
        va_start(ap, fmt);
        int k = vsnprintf(b->s ? b->s + b->len : NULL, b->s ? b->cap - b->len : 0, fmt, ap);
        va_end(ap);
        if (k < 0) return;
        if (b->s && b->len + (size_t)k < b->cap) { b->len += (size_t)k; return; }
        size_t cap = (b->cap ? b->cap : 512) * 2 + (size_t)k;
        char *ns = realloc(b->s, cap);
        if (!ns) return;
        b->s = ns;
        b->cap = cap;
        b->s[b->len] = '\0';
    }
}

static void hex(buf_t *b, const char *s)
{
    for (; *s; s++) bp(b, "%02x", (unsigned char)*s);
}

static void wpa_psk(buf_t *b, const char *psk)
{
    if (strlen(psk) == 64) bp(b, "\tpsk=%s\n", psk);
    else bp(b, "\tpsk=\"%s\"\n", psk);        /* wpa_supplicant takes up to the last quote */
}

int fxn_write_system(const char *root, const fxn_config_t *c)
{
    int r = 0;
    buf_t b = { 0 };
    const char *head = "# Written by flexidon-net from " FXN_CONF "; changes here are lost.\n";

    /* Ethernet */
    bp(&b, "%sauto lo\niface lo inet loopback\n\nauto eth0\n", head);
    if (c->eth.dhcp) {
        bp(&b, "iface eth0 inet dhcp\n");
    } else {
        bp(&b, "iface eth0 inet static\n\taddress %s\n\tnetmask %s\n", c->eth.address, c->eth.netmask);
        if (c->eth.gateway[0]) bp(&b, "\tgateway %s\n", c->eth.gateway);
    }
    mkdirs(root, "/etc/network");
    r |= write_file(root, "/etc/network/interfaces", 0644, b.s);

    /* DNS: ours while Ethernet has a fixed address, else dhcpcd's */
    bool own_dns = !c->eth.dhcp;
    if (own_dns) {
        b.len = 0;
        bp(&b, "%s", head);
        const char *d[4] = { c->eth.dns1, c->eth.dns2,
                             c->wifi == FXN_WIFI_CLIENT && !c->wip.dhcp ? c->wip.dns1 : "",
                             c->wifi == FXN_WIFI_CLIENT && !c->wip.dhcp ? c->wip.dns2 : "" };
        for (int i = 0; i < 4; i++) if (d[i][0]) bp(&b, "nameserver %s\n", d[i]);
    }

    mkdirs(root, FXN_DIR);
    char dir[300];
    path(dir, sizeof(dir), root, FXN_DIR);
    chmod(dir, 0700);
    /* a copy for flexidon-net-if: a DHCP client that stops rewrites resolv.conf */
    char keep[300];
    path(keep, sizeof(keep), root, FXN_DIR "/resolv.conf");
    if (own_dns) {
        r |= write_file(root, "/etc/resolv.conf", 0644, b.s);
        r |= write_file(root, FXN_DIR "/resolv.conf", 0644, b.s);
    } else unlink(keep);

    /* Wi-Fi */
    b.len = 0;
    const fxn_ip_t *wip = &c->wip;
    bp(&b, "%sROLE=%s\nCOUNTRY=%s\nOWN_DNS=%d\n", head, role_name(c->wifi), c->country, own_dns);
    if (c->wifi == FXN_WIFI_HOTSPOT)
        bp(&b, "MODE=static\nADDRESS=%s\nPREFIX=%d\nGATEWAY=\n", FXN_AP_ADDRESS, fxn_prefix(FXN_AP_NETMASK));
    else if (wip->dhcp)
        bp(&b, "MODE=dhcp\nADDRESS=\nPREFIX=\nGATEWAY=\n");
    else
        bp(&b, "MODE=static\nADDRESS=%s\nPREFIX=%d\nGATEWAY=%s\n", wip->address, fxn_prefix(wip->netmask), wip->gateway);
    r |= write_file(root, FXN_DIR "/wlan0.env", 0600, b.s);

    b.len = 0;
    bp(&b, "%sctrl_interface=/var/run/wpa_supplicant\ncountry=%s\n", head, c->country);
    if (c->wifi == FXN_WIFI_CLIENT) {
        bp(&b, "network={\n\tssid=");
        hex(&b, c->ssid);
        bp(&b, "\n%s", c->hidden ? "\tscan_ssid=1\n" : "");
        if (c->open) bp(&b, "\tkey_mgmt=NONE\n");
        else { bp(&b, "\tkey_mgmt=WPA-PSK\n"); wpa_psk(&b, c->psk); }
        bp(&b, "}\n");
    } else if (c->wifi == FXN_WIFI_HOTSPOT) {
        bp(&b, "network={\n\tssid=");
        hex(&b, c->ap_ssid);
        bp(&b, "\n\tmode=2\n\tfrequency=%d\n\tkey_mgmt=WPA-PSK\n\tproto=RSN\n\tpairwise=CCMP\n\tgroup=CCMP\n", 2407 + 5 * c->ap_channel);
        wpa_psk(&b, c->ap_psk);
        bp(&b, "}\n");
    }
    r |= write_file(root, FXN_DIR "/wpa_supplicant-wlan0.conf", 0600, b.s);

    b.len = 0;
    bp(&b, "%sinterface wlan0\nstart %s\nend %s\nmax_leases 90\nlease_file /run/udhcpd-wlan0.leases\n"
           "pidfile /run/udhcpd-wlan0.pid\noption subnet %s\noption lease 3600\n",
       head, FXN_AP_FIRST, FXN_AP_LAST, FXN_AP_NETMASK);
    r |= write_file(root, FXN_DIR "/udhcpd-wlan0.conf", 0600, b.s);

    /* device name */
    b.len = 0;
    bp(&b, "%s\n", c->hostname);
    r |= write_file(root, "/etc/hostname", 0644, b.s);
    char hp[300], line[512];
    path(hp, sizeof(hp), root, "/etc/hosts");
    FILE *f = fopen(hp, "r");
    bool done = false;
    b.len = 0;
    while (f && fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "127.0.1.1", 9) && (line[9] == ' ' || line[9] == '\t')) {
            if (!done) bp(&b, "127.0.1.1 %s\n", c->hostname);
            done = true;
        } else {
            bp(&b, "%s", line);
        }
    }
    if (f) fclose(f);
    if (!b.s || !strstr(b.s, "localhost")) bp(&b, "127.0.0.1\tlocalhost\n");
    if (!done) bp(&b, "127.0.1.1 %s\n", c->hostname);
    r |= write_file(root, "/etc/hosts", 0644, b.s);
    free(b.s);
    return r ? -1 : 0;
}

/* ---- safe apply -------------------------------------------------------------------------- */

int fxn_begin_change(const char *root)
{
    if (fxn_pending_left(root) >= 0) return 0;          /* prev already holds the kept settings */
    fxn_config_t cur;
    fxn_load(root, &cur);
    mkdirs(root, "/etc/plc");
    struct json_object *o = fxn_to_json(&cur, true);
    int r = write_file(root, FXN_PREV, 0600, json_object_to_json_string_ext(o, JSON_C_TO_STRING_PRETTY));
    json_object_put(o);
    return r;
}

long fxn_pending_left(const char *root)
{
    char p[300], line[64];
    path(p, sizeof(p), root, FXN_PENDING);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    long deadline = -1;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, "deadline=", 9)) deadline = atol(line + 9);
    fclose(f);
    if (deadline < 0) return -1;
    long left = deadline - (long)time(NULL);
    return left < 0 ? 0 : left;
}
