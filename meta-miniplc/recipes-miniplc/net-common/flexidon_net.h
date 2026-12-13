/*
 * flexidon_net --- the device's network settings, shared by plc-firmware (REST, web)
 * and miniplc-hmi (display), like flexidon_about.
 *
 *   /etc/plc/network.json       the settings (mode 0600: Wi-Fi passwords)
 *   /etc/plc/network.prev.json  the settings before an unconfirmed change (safe apply)
 *   /etc/plc/network.pending    deadline of that change; gone once kept or undone
 *
 * fxn_write_system() turns the settings into the files the system uses:
 *   /etc/network/interfaces     Ethernet (ifupdown, dhcpcd for DHCP)
 *   /etc/flexidon/net/          Wi-Fi: wlan0.env for flexidon-net-if, wpa_supplicant
 *                               (client or hotspot), udhcpd (hotspot), all mode 0600
 *   /etc/resolv.conf            only while Ethernet has a fixed address
 *   /etc/hostname, /etc/hosts   device name
 * Bringing interfaces up and down, scanning and the safe-apply timer are the command
 * flexidon-net (flexidon_net_cli.c); screens run it, they never run ip or iw.
 *
 * Every function takes ROOT, "" on the device; tests use a folder (FLEXIDON_ROOT).
 * CAN is shown only (a placeholder until a CAN board is chosen).
 */
#ifndef FLEXIDON_NET_H
#define FLEXIDON_NET_H

#include <stdbool.h>
#include <stddef.h>

struct json_object;

#define FXN_CONF        "/etc/plc/network.json"
#define FXN_PREV        "/etc/plc/network.prev.json"
#define FXN_PENDING     "/etc/plc/network.pending"
#define FXN_OLD_CONF    "/etc/mdcu/network.conf"        /* the display's old file, read once */
#define FXN_DIR         "/etc/flexidon/net"
#define FXN_CLI         "/usr/bin/flexidon-net"
#define FXN_HOSTNAME     "flexidon"     /* default device name, as the image's (base-files bbappend) */
#define FXN_CONFIRM_SEC 60                              /* web changes: keep within this */

#define FXN_AP_ADDRESS  "192.168.50.1"                  /* hotspot: the device */
#define FXN_AP_NETMASK  "255.255.255.0"
#define FXN_AP_FIRST    "192.168.50.10"                 /* addresses it hands out */
#define FXN_AP_LAST     "192.168.50.100"

typedef struct {
    bool dhcp;
    char address[16], netmask[16], gateway[16], dns1[16], dns2[16];
} fxn_ip_t;

typedef enum { FXN_WIFI_OFF = 0, FXN_WIFI_CLIENT, FXN_WIFI_HOTSPOT } fxn_wifi_t;

typedef struct {
    char       hostname[64];
    fxn_ip_t   eth;
    fxn_wifi_t wifi;
    char       country[3];              /* "IN": legal channels and power */
    /* Wi-Fi: connect to a network */
    char       ssid[33];
    bool       open;                    /* no password */
    bool       hidden;                  /* not broadcast: search for it by name */
    char       psk[65];                 /* 8..63 characters, or 64 hex digits */
    fxn_ip_t   wip;
    /* Wi-Fi: hotspot (the device is the access point, at FXN_AP_ADDRESS) */
    char       ap_ssid[33];
    char       ap_psk[65];
    int        ap_channel;              /* 1..13 */
} fxn_config_t;

/* Defaults: device name FXN_HOSTNAME, Ethernet automatic, Wi-Fi off, country IN, hotspot
 * "FlexiDon-<4 hex>" on channel 6 without a password yet. */
void fxn_defaults(const char *root, fxn_config_t *c);

/* The settings: network.json, else the display's old file, else the defaults.
 * Returns 0 if network.json was read, 1 otherwise. */
int fxn_load(const char *root, fxn_config_t *c);

/* Writes network.json (0600, atomically). 0 or -1. */
int fxn_save(const char *root, const fxn_config_t *c);

/* JSON as the screens use it. secrets: with the passwords (only for the file);
 * otherwise "passwordSet" instead. */
struct json_object *fxn_to_json(const fxn_config_t *c, bool secrets);

/* base + what o has (an empty or missing password keeps base's). Then fxn_check.
 * 0, or -1 with a sentence for the user in err. */
int fxn_from_json(struct json_object *o, const fxn_config_t *base, fxn_config_t *out, char *err, size_t n);

/* 0, or -1 with a sentence for the user in err. */
int fxn_check(const fxn_config_t *c, char *err, size_t n);

/* The system files from c (see the top). 0 or -1. */
int fxn_write_system(const char *root, const fxn_config_t *c);

/* Before an unconfirmed change: the current settings become network.prev.json, unless
 * a change is already waiting (then prev stays the last kept settings). */
int fxn_begin_change(const char *root);

/* Seconds left to keep the waiting change, -1 if none waits. */
long fxn_pending_left(const char *root);

/* "255.255.255.0" -> 24; -1 if not a contiguous mask. */
int fxn_prefix(const char *netmask);

/* ROOT for the functions above: $FLEXIDON_ROOT (tests), else "". */
const char *fxn_root(void);

/* The flexidon-net command: $FLEXIDON_NET_CLI (tests), else FXN_CLI. */
const char *fxn_cli(void);

#endif
