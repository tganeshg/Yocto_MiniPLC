/* flexidon_net on the PC: settings, checks, the files the system uses. See run_host_test.sh. */
#include "flexidon_net.h"

#include <json-c/json.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int passed, failed;
static const char *R;
#define CHECK(c, what) do { if (c) { passed++; printf("  ok   %s\n", what); } else { failed++; printf("  FAIL %s\n", what); } } while (0)

static char *slurp(const char *rel)
{
    static char buf[8192];
    char p[512];
    snprintf(p, sizeof(p), "%s%s", R, rel);
    FILE *f = fopen(p, "r");
    buf[0] = '\0';
    if (!f) return buf;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static void put(const char *rel, const char *text)
{
    char p[512];
    snprintf(p, sizeof(p), "%s%s", R, rel);
    FILE *f = fopen(p, "w");
    if (!f) { perror(p); exit(2); }
    fputs(text, f);
    fclose(f);
}

static int mode_of(const char *rel)
{
    char p[512];
    struct stat st;
    snprintf(p, sizeof(p), "%s%s", R, rel);
    return stat(p, &st) == 0 ? (int)(st.st_mode & 0777) : -1;
}

/* fxn_from_json on top of base; returns 0 or -1, error in err */
static int try(const fxn_config_t *base, const char *json, fxn_config_t *out, char *err)
{
    struct json_object *o = json_tokener_parse(json);
    int r = fxn_from_json(o, base, out, err, 256);
    json_object_put(o);
    return r;
}

static int rejects(const fxn_config_t *base, const char *json, const char *words)
{
    fxn_config_t t;
    char err[256];
    int r = try(base, json, &t, err);
    if (r == 0) { printf("       accepted: %s\n", json); return 0; }
    if (!strstr(err, words)) { printf("       error was: %s\n", err); return 0; }
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "net_test ROOT\n"); return 2; }
    R = argv[1];
    fxn_config_t c, t;
    char err[256];

    puts("== defaults and the display's old file");
    put("/etc/hostname", "raspberrypi\n");
    put("/proc/cpuinfo", "processor\t: 0\nSerial\t\t: 0000000012801acf\n");
    CHECK(fxn_load(R, &c) == 1 && c.eth.dhcp && c.wifi == FXN_WIFI_OFF, "nothing saved: Ethernet automatic, Wi-Fi off");
    CHECK(!strcmp(c.hostname, "flexidon") && !strcmp(c.country, "IN") && !strcmp(c.ap_ssid, "FlexiDon-1ACF") && c.ap_channel == 6,
          "device name flexidon (not the board's raspberrypi), country IN, hotspot FlexiDon-1ACF on channel 6");
    put("/etc/mdcu/network.conf", "# old\nmode=static\niface=eth0\naddress=192.168.1.50\nnetmask=255.255.255.0\ngateway=192.168.1.1\ndns1=8.8.8.8\ndns2=\n");
    fxn_load(R, &c);
    CHECK(!c.eth.dhcp && !strcmp(c.eth.address, "192.168.1.50") && !strcmp(c.eth.gateway, "192.168.1.1") && !strcmp(c.eth.dns1, "8.8.8.8"),
          "the display's old fixed address is taken over");

    puts("== checks");
    fxn_defaults(R, &c);
    CHECK(try(&c, "{\"ethernet\":{\"mode\":\"static\",\"address\":\" 10.0.0.5 \",\"netmask\":\"255.255.255.0\",\"gateway\":\"10.0.0.1\",\"dns\":[\"1.1.1.1\",\"\"]}}", &t, err) == 0
          && !strcmp(t.eth.address, "10.0.0.5") && !strcmp(t.eth.dns1, "1.1.1.1") && !t.eth.dns2[0], "a fixed Ethernet address (spaces trimmed)");
    CHECK(rejects(&c, "{\"ethernet\":{\"mode\":\"static\",\"address\":\"10.0.0.300\",\"netmask\":\"255.255.255.0\"}}", "is not an IP address"), "a wrong address");
    CHECK(rejects(&c, "{\"ethernet\":{\"mode\":\"static\",\"address\":\"10.0.0.5\",\"netmask\":\"255.0.255.0\"}}", "subnet mask"), "a mask with holes");
    CHECK(rejects(&c, "{\"ethernet\":{\"mode\":\"static\",\"address\":\"10.0.0.255\",\"netmask\":\"255.255.255.0\"}}", "not a device address"), "the broadcast address");
    CHECK(rejects(&c, "{\"ethernet\":{\"mode\":\"static\",\"address\":\"10.0.0.5\",\"netmask\":\"255.255.255.0\",\"gateway\":\"10.0.1.1\"}}", "not in the network"), "a gateway outside the network");
    CHECK(rejects(&c, "{\"ethernet\":{\"mode\":\"static\",\"address\":\"127.0.0.5\",\"netmask\":\"255.0.0.0\"}}", "cannot be used"), "loopback");
    CHECK(rejects(&c, "{\"ethernet\":{\"mode\":\"static\",\"address\":\"10.0.0.5\",\"netmask\":\"255.255.255.0\",\"dns\":[\"x\"]}}", "DNS server"), "a wrong DNS server");
    CHECK(rejects(&c, "{\"ethernet\":{\"mode\":\"static\",\"address\":\"10.0.0.5\",\"netmask\":\"255.255.255.0\",\"dns\":[\"1.1.1.1\",\"8.8.8.8\",\"9.9.9.9\"]}}", "at most two"), "three DNS servers");
    CHECK(rejects(&c, "{\"ethernet\":{\"mode\":\"manual\"}}", "automatic or fixed"), "an unknown address mode");
    CHECK(rejects(&c, "{\"hostname\":\"bad name\"}", "device name"), "a device name with a space");
    CHECK(rejects(&c, "{\"hostname\":\"-x\"}", "device name"), "a device name starting with a dash");
    CHECK(rejects(&c, "{\"wifi\":{\"role\":\"client\"}}", "choose the network"), "Wi-Fi on without a network");
    CHECK(rejects(&c, "{\"wifi\":{\"role\":\"client\",\"client\":{\"ssid\":\"Plant-WiFi\"}}}", "enter the password"), "a WPA2 network without a password");
    CHECK(rejects(&c, "{\"wifi\":{\"role\":\"client\",\"client\":{\"ssid\":\"Plant-WiFi\",\"password\":\"short\"}}}", "8 to 63"), "a password too short");
    CHECK(rejects(&c, "{\"wifi\":{\"role\":\"client\",\"client\":{\"ssid\":\"Plant-WiFi\",\"password\":\"line\\nbreak!\"}}}", "only have letters"), "a password with a line break");
    CHECK(rejects(&c, "{\"wifi\":{\"role\":\"client\",\"country\":\"in\",\"client\":{\"ssid\":\"A\",\"security\":\"open\"}}}", "two-letter"), "a lower-case country");
    CHECK(rejects(&c, "{\"wifi\":{\"role\":\"mesh\"}}", "off, connected"), "an unknown Wi-Fi use");
    CHECK(rejects(&c, "{\"wifi\":{\"role\":\"hotspot\"}}", "set a password"), "a hotspot without a password");
    CHECK(rejects(&c, "{\"wifi\":{\"role\":\"hotspot\",\"hotspot\":{\"password\":\"12345678\",\"channel\":14}}}", "channel"), "channel 14");
    CHECK(rejects(&c, "{\"ethernet\":{\"mode\":\"static\",\"address\":\"192.168.50.7\",\"netmask\":\"255.255.255.0\"},\"wifi\":{\"role\":\"hotspot\",\"hotspot\":{\"password\":\"12345678\"}}}", "hotspot's network"),
          "Ethernet in the hotspot's network");
    CHECK(rejects(&c, "{\"ethernet\":{\"mode\":\"static\",\"address\":\"10.0.0.5\",\"netmask\":\"255.255.255.0\"},\"wifi\":{\"role\":\"client\",\"client\":{\"ssid\":\"A\",\"security\":\"open\",\"mode\":\"static\",\"address\":\"10.0.0.6\",\"netmask\":\"255.255.255.0\"}}}", "same network"),
          "Wi-Fi and Ethernet fixed in the same network");
    CHECK(rejects(&c, "[1]", "JSON object"), "not an object");

    puts("== passwords");
    CHECK(try(&c, "{\"wifi\":{\"role\":\"client\",\"client\":{\"ssid\":\"Plant \\\"A\\\"\",\"password\":\"pa\\\"ss word!\"}}}", &t, err) == 0
          && !strcmp(t.psk, "pa\"ss word!"), "a password with quotes and spaces");
    fxn_config_t k = t;
    CHECK(try(&k, "{\"wifi\":{\"role\":\"client\",\"client\":{\"ssid\":\"Plant \\\"A\\\"\",\"password\":\"\"}}}", &t, err) == 0 && !strcmp(t.psk, "pa\"ss word!"),
          "an empty password keeps the saved one");
    CHECK(try(&k, "{\"wifi\":{\"client\":{\"ssid\":\"Other\"}}}", &t, err) != 0 && strstr(err, "password of Other"),
          "another network does not get the saved password");
    CHECK(try(&k, "{\"wifi\":{\"client\":{\"security\":\"open\"}}}", &t, err) == 0 && !t.psk[0], "an open network: no password kept");
    struct json_object *pub = fxn_to_json(&k, false);
    const char *ps = json_object_to_json_string(pub);
    CHECK(!strstr(ps, "pa\\\"ss") && !strstr(ps, "\"password\"") && (strstr(ps, "\"passwordSet\":true") || strstr(ps, "\"passwordSet\": true")), "the screens get passwordSet, never the password");
    json_object_put(pub);
    CHECK(try(&c, "{\"wifi\":{\"role\":\"client\",\"client\":{\"ssid\":\"X\",\"password\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}}}", &t, err) == 0, "a 64-hex-digit key");
    CHECK(rejects(&c, "{\"wifi\":{\"role\":\"client\",\"client\":{\"ssid\":\"X\",\"password\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg\"}}}", "hex"), "64 characters that are not hex");

    puts("== system files");
    fxn_defaults(R, &c);
    try(&c, "{\"hostname\":\"line-3\",\"ethernet\":{\"mode\":\"static\",\"address\":\"10.0.0.5\",\"netmask\":\"255.255.255.0\",\"gateway\":\"10.0.0.1\",\"dns\":[\"10.0.0.1\"]},"
            "\"wifi\":{\"role\":\"client\",\"country\":\"DE\",\"client\":{\"ssid\":\"Plant \\\"A\\\"\",\"hidden\":true,\"password\":\"pa\\\"ss word!\"}}}", &c, err);
    put("/etc/hosts", "127.0.0.1\tlocalhost\n127.0.1.1 raspberrypi\n::1 ip6-localhost\n");
    CHECK(fxn_write_system(R, &c) == 0, "written");
    const char *s = slurp("/etc/network/interfaces");
    CHECK(strstr(s, "iface eth0 inet static\n\taddress 10.0.0.5\n\tnetmask 255.255.255.0\n\tgateway 10.0.0.1\n") && strstr(s, "auto eth0"), "interfaces: Ethernet fixed");
    CHECK(!strcmp(slurp("/etc/resolv.conf") + strcspn(slurp("/etc/resolv.conf"), "\n") + 1, "nameserver 10.0.0.1\n"), "resolv.conf: Ethernet's DNS server");
    CHECK(!strcmp(slurp("/etc/flexidon/net/resolv.conf"), slurp("/etc/resolv.conf")), "and a copy for flexidon-net-if");
    s = slurp("/etc/flexidon/net/wlan0.env");
    CHECK(strstr(s, "ROLE=client\n") && strstr(s, "COUNTRY=DE\n") && strstr(s, "OWN_DNS=1\n") && strstr(s, "MODE=dhcp\n"), "wlan0.env: network, DE, our DNS, automatic");
    s = slurp("/etc/flexidon/net/wpa_supplicant-wlan0.conf");
    CHECK(strstr(s, "ssid=506c616e742022412" "2\n") && strstr(s, "scan_ssid=1") && strstr(s, "psk=\"pa\"ss word!\"\n") && strstr(s, "country=DE"),
          "wpa_supplicant: name in hex, hidden, password");
    CHECK(mode_of("/etc/flexidon/net/wpa_supplicant-wlan0.conf") == 0600 && mode_of("/etc/flexidon/net") == 0700, "Wi-Fi files readable by root only");
    s = slurp("/etc/hosts");
    CHECK(strstr(s, "127.0.1.1 line-3\n") && !strstr(s, "raspberrypi") && strstr(s, "::1 ip6-localhost") && !strcmp(slurp("/etc/hostname"), "line-3\n"), "device name in hostname and hosts");

    try(&c, "{\"ethernet\":{\"mode\":\"dhcp\"},\"wifi\":{\"role\":\"hotspot\",\"hotspot\":{\"ssid\":\"FlexiDon-1ACF\",\"password\":\"commission1\",\"channel\":11}}}", &c, err);
    put("/etc/resolv.conf", "nameserver 10.42.0.1\n");
    fxn_write_system(R, &c);
    s = slurp("/etc/flexidon/net/wpa_supplicant-wlan0.conf");
    CHECK(strstr(s, "mode=2") && strstr(s, "frequency=2462") && strstr(s, "psk=\"commission1\"") && strstr(s, "proto=RSN"), "hotspot: channel 11, WPA2");
    s = slurp("/etc/flexidon/net/wlan0.env");
    CHECK(strstr(s, "ROLE=hotspot") && strstr(s, "ADDRESS=192.168.50.1\nPREFIX=24") && strstr(s, "OWN_DNS=0"), "hotspot at 192.168.50.1/24");
    s = slurp("/etc/flexidon/net/udhcpd-wlan0.conf");
    CHECK(strstr(s, "start 192.168.50.10") && strstr(s, "end 192.168.50.100") && !strstr(s, "router"), "hands out .10 to .100, no gateway");
    CHECK(strstr(slurp("/etc/network/interfaces"), "iface eth0 inet dhcp") && !strcmp(slurp("/etc/resolv.conf"), "nameserver 10.42.0.1\n"), "Ethernet automatic: DNS left to DHCP");
    CHECK(mode_of("/etc/flexidon/net/resolv.conf") == -1, "and no copy");

    puts("== save, safe apply");
    CHECK(fxn_save(R, &c) == 0 && mode_of(FXN_CONF) == 0600, "network.json written, root only");
    fxn_config_t back;
    CHECK(fxn_load(R, &back) == 0 && back.wifi == FXN_WIFI_HOTSPOT && !strcmp(back.ap_psk, "commission1") && back.ap_channel == 11, "read back as saved");
    CHECK(fxn_pending_left(R) == -1, "nothing waiting");
    CHECK(fxn_begin_change(R) == 0 && strstr(slurp(FXN_PREV), "commission1"), "before a change: the settings are kept aside");
    put(FXN_PENDING, "deadline=4102444800\npid=1\n");
    back.ap_channel = 1;
    fxn_save(R, &back);
    fxn_begin_change(R);
    CHECK(strstr(slurp(FXN_PREV), "\"channel\":11") || strstr(slurp(FXN_PREV), "\"channel\": 11"), "a second change while one waits: the kept settings stay aside");
    CHECK(fxn_pending_left(R) > 1000, "seconds left");
    CHECK(fxn_prefix("255.255.255.0") == 24 && fxn_prefix("255.255.0.255") == -1 && fxn_prefix("x") == -1, "masks");

    printf("net: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
