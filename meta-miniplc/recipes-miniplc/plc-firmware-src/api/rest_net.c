/*
 * GET /api/system/network --- the device's network as it is now: every interface
 * with its link and IPv4 addresses, the default route, the DNS servers and how
 * the address is obtained (DHCP or static, from the HMI's network.conf).
 * Read only; nothing here changes the network.
 */
#define _GNU_SOURCE
#include "rest_net.h"
#include "rest_util.h"

#include <civetweb.h>
#include <json-c/json.h>

#include <arpa/inet.h>
#include <dirent.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef NET_SYS_DIR                      /* the test uses its own */
#define NET_SYS_DIR  "/sys/class/net"
#define NET_ROUTE    "/proc/net/route"
#define NET_RESOLV   "/etc/resolv.conf"
#define NET_CONF     "/etc/mdcu/network.conf"
#endif

/* First line of a sysfs file; "" if it cannot be read (e.g. carrier while down). */
static void sys_line(const char *ifname, const char *attr, char *out, size_t n)
{
    char p[256];
    out[0] = '\0';
    snprintf(p, sizeof(p), NET_SYS_DIR "/%s/%s", ifname, attr);
    FILE *f = fopen(p, "r");
    if (!f) return;
    if (fgets(out, (int)n, f)) out[strcspn(out, "\n")] = '\0';
    fclose(f);
}

static bool is_dir(const char *ifname, const char *sub)
{
    char p[256];
    struct stat st;
    snprintf(p, sizeof(p), NET_SYS_DIR "/%s/%s", ifname, sub);
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Default route: gateway and interface. */
static void default_route(char *gw, size_t gn, char *dev, size_t dn)
{
    char line[256];
    gw[0] = dev[0] = '\0';
    FILE *f = fopen(NET_ROUTE, "r");
    if (!f) return;
    if (!fgets(line, sizeof(line), f)) { fclose(f); return; }       /* header */
    unsigned best = ~0u;
    while (fgets(line, sizeof(line), f)) {
        char ifn[IFNAMSIZ + 1];
        unsigned dest, g, flags, refcnt, use, metric, mask;
        if (sscanf(line, "%16s %x %x %x %u %u %u %x", ifn, &dest, &g, &flags, &refcnt, &use, &metric, &mask) != 8) continue;
        if (dest != 0 || mask != 0 || !(flags & 0x1) || !(flags & 0x2) || metric >= best) continue;   /* up, gateway */
        struct in_addr a = { .s_addr = g };
        inet_ntop(AF_INET, &a, gw, (socklen_t)gn);
        snprintf(dev, dn, "%s", ifn);
        best = metric;
    }
    fclose(f);
}

static struct json_object *dns_servers(void)
{
    struct json_object *arr = json_object_new_array();
    char line[256], ip[64];
    FILE *f = fopen(NET_RESOLV, "r");
    if (!f) return arr;
    while (fgets(line, sizeof(line), f) && json_object_array_length(arr) < 4)
        if (sscanf(line, " nameserver %63s", ip) == 1) json_object_array_add(arr, json_object_new_string(ip));
    fclose(f);
    return arr;
}

/* mode and iface from the HMI's network.conf; "" if missing. */
static void net_conf(char *mode, size_t mn, char *iface, size_t in)
{
    char line[256], k[32], v[64];
    mode[0] = iface[0] = '\0';
    FILE *f = fopen(NET_CONF, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        v[0] = '\0';
        if (line[0] == '#' || sscanf(line, " %31[^= ] = %63s", k, v) < 1) continue;
        if (!strcmp(k, "mode")) snprintf(mode, mn, "%s", v);
        else if (!strcmp(k, "iface")) snprintf(iface, in, "%s", v);
    }
    fclose(f);
}

static int handle_network(struct mg_connection *conn, void *cbdata)
{
    (void)cbdata;
    if (rest_options(conn)) return 204;
    const struct mg_request_info *ri = mg_get_request_info(conn);
    if (strcmp(ri->request_method, "GET") != 0) { rest_reply_error(conn, 405, "GET only"); return 405; }

    char gw[INET_ADDRSTRLEN], gwdev[IFNAMSIZ + 1], mode[16], cfg_if[IFNAMSIZ + 1], host[64] = "";
    default_route(gw, sizeof(gw), gwdev, sizeof(gwdev));
    net_conf(mode, sizeof(mode), cfg_if, sizeof(cfg_if));
    (void)gethostname(host, sizeof(host) - 1);

    struct ifaddrs *ifa = NULL;
    (void)getifaddrs(&ifa);
    struct json_object *list = json_object_new_array();
    struct dirent **names = NULL;
    int n = scandir(NET_SYS_DIR, &names, NULL, alphasort);
    for (int i = 0; i < n; i++) {
        const char *nm = names[i]->d_name;
        char op[32], car[8], mac[32], speed[16];
        if (nm[0] == '.' || !strcmp(nm, "lo") || strlen(nm) > IFNAMSIZ) continue;
        sys_line(nm, "operstate", op, sizeof(op));
        sys_line(nm, "carrier", car, sizeof(car));
        sys_line(nm, "address", mac, sizeof(mac));
        sys_line(nm, "speed", speed, sizeof(speed));
        bool wifi = is_dir(nm, "wireless") || is_dir(nm, "phy80211");

        struct json_object *o = json_object_new_object();
        json_object_object_add(o, "name", json_object_new_string(nm));
        json_object_object_add(o, "kind", json_object_new_string(wifi ? "wireless" : "ethernet"));
        json_object_object_add(o, "mac", json_object_new_string(mac));
        json_object_object_add(o, "state", json_object_new_string(op[0] ? op : "unknown"));
        json_object_object_add(o, "carrier", car[0] ? json_object_new_boolean(car[0] == '1') : NULL);
        int mbit = atoi(speed);
        json_object_object_add(o, "speedMbit", mbit > 0 ? json_object_new_int(mbit) : NULL);
        struct json_object *addrs = json_object_new_array();
        for (struct ifaddrs *p = ifa; p; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET || strcmp(p->ifa_name, nm) != 0) continue;
            char a[INET_ADDRSTRLEN] = "", m[INET_ADDRSTRLEN] = "";
            inet_ntop(AF_INET, &((struct sockaddr_in *)p->ifa_addr)->sin_addr, a, sizeof(a));
            uint32_t mask = 0;
            if (p->ifa_netmask) {
                mask = ntohl(((struct sockaddr_in *)p->ifa_netmask)->sin_addr.s_addr);
                inet_ntop(AF_INET, &((struct sockaddr_in *)p->ifa_netmask)->sin_addr, m, sizeof(m));
            }
            struct json_object *e = json_object_new_object();
            json_object_object_add(e, "address", json_object_new_string(a));
            json_object_object_add(e, "netmask", json_object_new_string(m));
            json_object_object_add(e, "prefix", json_object_new_int(__builtin_popcount(mask)));
            json_object_array_add(addrs, e);
        }
        json_object_object_add(o, "ipv4", addrs);
        json_object_object_add(o, "gateway", !strcmp(gwdev, nm) ? json_object_new_string(gw) : NULL);
        json_object_object_add(o, "config", !strcmp(cfg_if, nm) && mode[0] ? json_object_new_string(mode) : NULL);
        json_object_array_add(list, o);
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
    if (ifa) freeifaddrs(ifa);

    struct json_object *r = json_object_new_object();
    json_object_object_add(r, "hostname", json_object_new_string(host));
    json_object_object_add(r, "interfaces", list);
    struct json_object *route = NULL;
    if (gw[0]) {
        route = json_object_new_object();
        json_object_object_add(route, "gateway", json_object_new_string(gw));
        json_object_object_add(route, "interface", json_object_new_string(gwdev));
    }
    json_object_object_add(r, "defaultRoute", route);
    json_object_object_add(r, "dns", dns_servers());
    rest_reply_json(conn, 200, r);
    return 200;
}

void rest_net_register(struct mg_context *ctx)
{
    mg_set_request_handler(ctx, "/api/system/network", handle_network, NULL);
}
