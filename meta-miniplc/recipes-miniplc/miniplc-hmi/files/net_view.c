/**
 * @file net_view.c
 * Network settings on the display; see net_view.h. Words as on the web page
 * (web domain/network.js): Automatic / Fixed, Join a network / Hotspot.
 */
#include "net_view.h"
#include "flexidon_net.h"

#include <json-c/json.h>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#define HEAD_H   56
#define FOOT_H   60
#define KB_H     210
#define LABEL_W  190
#define FIELD_W  330
#define STATUS_EVERY 3          /* seconds between Wi-Fi state reads while open */

static const char *const COUNTRY_CODE[] = { "IN", "AE", "AU", "CN", "DE", "FR", "GB", "JP", "SA", "SG", "US" };
static const char COUNTRY_NAME[] =
    "India\nUnited Arab Emirates\nAustralia\nChina\nGermany\nFrance\nUnited Kingdom\nJapan\n"
    "Saudi Arabia\nSingapore\nUnited States";
#define N_COUNTRY ((int)(sizeof(COUNTRY_CODE) / sizeof(COUNTRY_CODE[0])))

static nv_theme_t T;
static nv_page_t page;
static fxn_config_t cfg;                 /* as saved, read when a page opens */

static lv_obj_t *root, *body, *title, *foot, *msg, *save_btn, *kb;
/* page widgets; NULL when not on that page */
static lv_obj_t *st_lbl[4], *pend_box, *pend_lbl, *now_lbl;
static lv_obj_t *mode_bm, *ip_box, *ip_ta[5];
static lv_obj_t *role_bm, *client_box, *hotspot_box, *country_row, *country_dd;
static lv_obj_t *scan_list, *scan_btn_lbl, *ssid_ta, *pw_ta, *sec_bm, *hidden_cb;
static lv_obj_t *ap_ssid_ta, *ap_pw_ta, *channel_dd, *name_ta, *can_lbl;
static char extra_country[3];            /* a saved country not in the list */

/* ---------------------------------------------------------------- worker */

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  cv = PTHREAD_COND_INITIALIZER;
static bool worker_on, want_scan, want_status, scanning, cmd_busy;
static char want_cmd[16];                /* "apply", "keep", "undo" */
static char *scan_out, *status_out;      /* taken by the screen */
static int  cmd_rc = -2;                 /* -2 nothing new; else the exit code */
static char cmd_done_name[16];

static char *run(const char *arg, int *rc)
{
    char cmd[300];
    snprintf(cmd, sizeof(cmd), "%s %s 2>/dev/null", fxn_cli(), arg);
    FILE *p = popen(cmd, "r");
    if (!p) { *rc = -1; return NULL; }
    size_t cap = 4096, len = 0;
    char *b = malloc(cap);
    size_t k;
    while (b && (k = fread(b + len, 1, cap - len - 1, p)) > 0) {
        len += k;
        if (len + 1 >= cap && cap < (1u << 16)) { char *nb = realloc(b, cap *= 2); if (!nb) { free(b); b = NULL; } else b = nb; }
        else if (len + 1 >= cap) break;
    }
    if (b) b[len] = '\0';
    int st = pclose(p);
    *rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return b;
}

static void *worker(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&mx);
        while (!want_scan && !want_status && !want_cmd[0]) pthread_cond_wait(&cv, &mx);
        char cmd[16];
        snprintf(cmd, sizeof(cmd), "%s", want_cmd);
        bool scan = !cmd[0] && want_scan, status = !cmd[0] && !scan && want_status;
        if (cmd[0]) want_cmd[0] = '\0';
        if (scan) want_scan = false;
        if (status) want_status = false;
        pthread_mutex_unlock(&mx);

        int rc;
        char *out = run(cmd[0] ? cmd : scan ? "scan" : "status", &rc);
        pthread_mutex_lock(&mx);
        if (cmd[0]) { free(out); cmd_rc = rc; snprintf(cmd_done_name, sizeof(cmd_done_name), "%s", cmd); cmd_busy = false; }
        else if (scan) { free(scan_out); scan_out = out; scanning = false; }
        else { free(status_out); status_out = out; }
        pthread_mutex_unlock(&mx);
    }
    return NULL;
}

static void ask(bool scan, bool status, const char *cmd)
{
    pthread_mutex_lock(&mx);
    if (!worker_on) {
        pthread_t t;
        if (pthread_create(&t, NULL, worker, NULL) == 0) { pthread_detach(t); worker_on = true; }
    }
    if (scan) { want_scan = true; scanning = true; }
    if (status) want_status = true;
    if (cmd) { snprintf(want_cmd, sizeof(want_cmd), "%s", cmd); cmd_busy = true; }
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mx);
}

static char *take(char **slot)
{
    pthread_mutex_lock(&mx);
    char *s = *slot;
    *slot = NULL;
    pthread_mutex_unlock(&mx);
    return s;
}

/* ---------------------------------------------------------------- state */

static bool if_ipv4(const char *ifname, char *ip, size_t n, char *mask, size_t mn)
{
    struct ifaddrs *ifa, *i;
    bool ok = false;
    if (getifaddrs(&ifa) != 0) return false;
    for (i = ifa; i && !ok; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && !strcmp(i->ifa_name, ifname)) {
            inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, ip, (socklen_t)n);
            if (mask && i->ifa_netmask) inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_netmask)->sin_addr, mask, (socklen_t)mn);
            ok = true;
        }
    freeifaddrs(ifa);
    return ok;
}

static int read_int(const char *path)
{
    FILE *f = fopen(path, "r");
    int v = -1;
    if (f) { if (fscanf(f, "%d", &v) != 1) v = -1; fclose(f); }
    return v;
}

/* "connected, 100 Mbit/s, 10.42.0.252" */
static lv_color_t eth_state(char *b, size_t n)
{
    char ip[16] = "", mask[16] = "";
    int carrier = read_int("/sys/class/net/eth0/carrier");
    if (carrier == 0) { snprintf(b, n, "no cable"); return T.red; }
    if (!if_ipv4("eth0", ip, sizeof(ip), mask, sizeof(mask))) { snprintf(b, n, "no address yet"); return T.yellow; }
    int speed = read_int("/sys/class/net/eth0/speed");
    if (speed > 0) snprintf(b, n, "connected, %d Mbit/s, %s", speed, ip);
    else snprintf(b, n, "connected, %s", ip);
    return T.green;
}

/* from the last `flexidon-net status` */
static struct { bool known, present; char state[16], ssid[33]; int signal, clients; char can[96]; } ws;

static const char *strength(int dbm) { return dbm >= -55 ? "strong" : dbm >= -70 ? "good" : "weak"; }

static lv_color_t wifi_state(char *b, size_t n)
{
    char ip[16] = "";
    if (!ws.known) { snprintf(b, n, "..."); return T.muted; }
    if (!ws.present) { snprintf(b, n, "no Wi-Fi adapter"); return T.yellow; }
    if (!strcmp(ws.state, "connected")) {
        if_ipv4("wlan0", ip, sizeof(ip), NULL, 0);
        snprintf(b, n, "connected to %s, signal %s%s%s", ws.ssid, strength(ws.signal), ip[0] ? ", " : "", ip);
        return T.green;
    }
    if (!strcmp(ws.state, "connecting")) { snprintf(b, n, "connecting to %s...", ws.ssid); return T.yellow; }
    if (!strcmp(ws.state, "hotspot")) {
        snprintf(b, n, "hotspot %s on, %d device%s", ws.ssid, ws.clients, ws.clients == 1 ? "" : "s");
        return T.green;
    }
    if (!strcmp(ws.state, "starting")) { snprintf(b, n, "hotspot starting..."); return T.yellow; }
    snprintf(b, n, "off");
    return T.muted;
}

static void parse_status(const char *s)
{
    struct json_object *o = s ? json_tokener_parse(s) : NULL, *w, *v, *can;
    if (!o) return;
    memset(&ws, 0, sizeof(ws));
    ws.known = true;
    if (json_object_object_get_ex(o, "wifi", &w)) {
        if (json_object_object_get_ex(w, "present", &v)) ws.present = json_object_get_boolean(v);
        if (json_object_object_get_ex(w, "state", &v)) snprintf(ws.state, sizeof(ws.state), "%s", json_object_get_string(v));
        if (json_object_object_get_ex(w, "ssid", &v) && json_object_get_type(v) == json_type_string)
            snprintf(ws.ssid, sizeof(ws.ssid), "%s", json_object_get_string(v));
        if (json_object_object_get_ex(w, "signal", &v)) ws.signal = json_object_get_int(v);
        if (json_object_object_get_ex(w, "clients", &v)) ws.clients = json_object_get_int(v);
    }
    if (json_object_object_get_ex(o, "can", &can) && json_object_is_type(can, json_type_array)) {
        size_t len = 0;
        for (size_t i = 0; i < json_object_array_length(can) && len < sizeof(ws.can) - 1; i++) {
            struct json_object *c = json_object_array_get_idx(can, i), *nm, *st;
            if (json_object_object_get_ex(c, "name", &nm) && json_object_object_get_ex(c, "state", &st))
                len += (size_t)snprintf(ws.can + len, sizeof(ws.can) - len, "%s%s %s", len ? ", " : "",
                                        json_object_get_string(nm), json_object_get_string(st));
        }
    }
    json_object_put(o);
}

/* ---------------------------------------------------------------- widgets */

static void set_text(lv_obj_t *l, const char *s)
{
    if (l && strcmp(lv_label_get_text(l), s) != 0) lv_label_set_text(l, s);
}

static void say(const char *s, lv_color_t c)
{
    if (!msg) return;
    set_text(msg, s);
    lv_obj_set_style_text_color(msg, c, 0);
}

static lv_obj_t *label(lv_obj_t *parent, const char *s, lv_color_t c)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_color(l, c, 0);
    lv_label_set_text(l, s);
    return l;
}

static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(b, 8, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

static lv_obj_t *row(lv_obj_t *parent, const char *name)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 10, 0);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *l = label(r, name, T.muted);
    lv_obj_set_width(l, LABEL_W);
    return r;
}

static void kb_show(lv_obj_t *ta)
{
    bool ip = lv_obj_get_user_data(ta) != NULL;
    lv_keyboard_set_textarea(kb, ta);
    lv_keyboard_set_mode(kb, ip ? LV_KEYBOARD_MODE_NUMBER : LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_clear_flag(kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(foot, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(body, LV_VER_RES - HEAD_H - KB_H);
    lv_obj_update_layout(root);
    lv_obj_scroll_to_view_recursive(ta, LV_ANIM_OFF);
}

static void kb_hide(void)
{
    if (!kb || lv_obj_has_flag(kb, LV_OBJ_FLAG_HIDDEN)) return;
    lv_keyboard_set_textarea(kb, NULL);
    lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(foot, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(body, LV_VER_RES - HEAD_H - FOOT_H);
}

static void ta_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *ta = lv_event_get_target(e);
    if (code == LV_EVENT_FOCUSED || code == LV_EVENT_CLICKED) kb_show(ta);
    else if (code == LV_EVENT_DEFOCUSED || code == LV_EVENT_READY || code == LV_EVENT_CANCEL) kb_hide();
}

static void kb_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) kb_hide();
}

static lv_obj_t *field(lv_obj_t *parent, const char *name, const char *text, bool ip, uint32_t max,
                       const char *placeholder, bool password)
{
    lv_obj_t *r = row(parent, name);
    lv_obj_t *ta = lv_textarea_create(r);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, max);
    if (ip) lv_textarea_set_accepted_chars(ta, "0123456789.");
    lv_obj_set_user_data(ta, ip ? (void *)1 : NULL);
    lv_textarea_set_password_mode(ta, password);
    lv_textarea_set_text(ta, text ? text : "");
    if (placeholder) lv_textarea_set_placeholder_text(ta, placeholder);
    lv_obj_set_width(ta, FIELD_W);
    lv_obj_set_style_bg_color(ta, T.tile, 0);
    lv_obj_set_style_border_color(ta, T.border, 0);
    lv_obj_set_style_border_color(ta, T.accent, LV_STATE_FOCUSED);
    lv_obj_set_style_text_color(ta, T.text, 0);
    lv_obj_set_style_text_color(ta, T.muted, LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_add_event_cb(ta, ta_cb, LV_EVENT_ALL, NULL);
    return ta;
}

static lv_obj_t *seg(lv_obj_t *parent, const char *const *map, int n, int sel, lv_event_cb_t cb)
{
    lv_obj_t *bm = lv_buttonmatrix_create(parent);
    lv_buttonmatrix_set_map(bm, map);
    /* CLICK_TRIG: VALUE_CHANGED on release, after the checked mark moved. Without it
     * LVGL sends it on press, and the callbacks would read the choice before. */
    lv_buttonmatrix_set_button_ctrl_all(bm, LV_BUTTONMATRIX_CTRL_CHECKABLE | LV_BUTTONMATRIX_CTRL_CLICK_TRIG);
    lv_buttonmatrix_set_one_checked(bm, true);
    lv_buttonmatrix_set_button_ctrl(bm, (uint32_t)sel, LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_obj_set_size(bm, 170 * n, 46);
    lv_obj_set_style_bg_opa(bm, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bm, 0, 0);
    lv_obj_set_style_pad_all(bm, 0, 0);
    lv_obj_set_style_pad_column(bm, 4, 0);
    lv_obj_set_style_bg_color(bm, T.tile, LV_PART_ITEMS);
    lv_obj_set_style_border_color(bm, T.border, LV_PART_ITEMS);
    lv_obj_set_style_border_width(bm, 1, LV_PART_ITEMS);
    lv_obj_set_style_text_color(bm, T.text, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(bm, 0, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(bm, T.accent, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(bm, lv_color_white(), LV_PART_ITEMS | LV_STATE_CHECKED);
    if (cb) lv_obj_add_event_cb(bm, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return bm;
}

static int seg_get(lv_obj_t *bm, int n)
{
    for (int i = 0; i < n; i++)
        if (lv_buttonmatrix_has_button_ctrl(bm, (uint32_t)i, LV_BUTTONMATRIX_CTRL_CHECKED)) return i;
    return 0;
}

static lv_obj_t *dropdown(lv_obj_t *parent, const char *options, int sel)
{
    lv_obj_t *dd = lv_dropdown_create(parent);
    lv_dropdown_set_options(dd, options);
    lv_dropdown_set_selected(dd, (uint32_t)sel);
    lv_obj_set_width(dd, FIELD_W);
    lv_obj_set_style_bg_color(dd, T.tile, 0);
    lv_obj_set_style_border_color(dd, T.border, 0);
    lv_obj_set_style_text_color(dd, T.text, 0);
    lv_obj_t *l = lv_dropdown_get_list(dd);
    lv_obj_set_style_bg_color(l, T.tile, 0);
    lv_obj_set_style_text_color(l, T.text, 0);
    lv_obj_set_style_max_height(l, 240, 0);
    return dd;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, lv_color_t bg, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, 44);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 18, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

/* ---------------------------------------------------------------- pages */

static void show_page(nv_page_t p);

static void back_cb(lv_event_t *e)
{
    (void)e;
    if (kb && !lv_obj_has_flag(kb, LV_OBJ_FLAG_HIDDEN)) { kb_hide(); return; }
    if (page != NV_LIST) { show_page(NV_LIST); return; }
    lv_obj_delete_async(root);
    root = NULL;
}

static void open_cb(lv_event_t *e) { show_page((nv_page_t)(intptr_t)lv_event_get_user_data(e)); }

static void keep_cb(lv_event_t *e)
{
    bool keep = lv_event_get_user_data(e) != NULL;
    if (cmd_busy) return;
    ask(false, false, keep ? "keep" : "undo");
    say(keep ? "Keeping..." : "Going back to the previous settings...", T.muted);
}

static void ip_fields(lv_obj_t *parent, const fxn_ip_t *ip)
{
    ip_box = box(parent);
    ip_ta[0] = field(ip_box, "IP address", ip->address, true, 15, "192.168.1.50", false);
    ip_ta[1] = field(ip_box, "Subnet mask", ip->netmask[0] ? ip->netmask : "255.255.255.0", true, 15, NULL, false);
    ip_ta[2] = field(ip_box, "Gateway", ip->gateway, true, 15, "optional", false);
    ip_ta[3] = field(ip_box, "DNS server 1", ip->dns1, true, 15, "optional", false);
    ip_ta[4] = field(ip_box, "DNS server 2", ip->dns2, true, 15, "optional", false);
    if (ip->dhcp) lv_obj_add_flag(ip_box, LV_OBJ_FLAG_HIDDEN);
}

static void mode_cb(lv_event_t *e)
{
    (void)e;
    if (seg_get(mode_bm, 2) == 1) lv_obj_clear_flag(ip_box, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(ip_box, LV_OBJ_FLAG_HIDDEN);
}

static const char *const MODE_MAP[] = { "Automatic", "Fixed", "" };

static void ip_section(lv_obj_t *parent, const fxn_ip_t *ip)
{
    lv_obj_t *r = row(parent, "Address");
    mode_bm = seg(r, MODE_MAP, 2, ip->dhcp ? 0 : 1, mode_cb);
    ip_fields(parent, ip);
}

static void ip_read(fxn_ip_t *ip)
{
    char *dst[5] = { ip->address, ip->netmask, ip->gateway, ip->dns1, ip->dns2 };
    ip->dhcp = seg_get(mode_bm, 2) == 0;
    for (int i = 0; i < 5; i++) {
        const char *s = lv_textarea_get_text(ip_ta[i]);
        snprintf(dst[i], 16, "%s", ip->dhcp ? "" : s ? s : "");
    }
}

static void list_row(lv_obj_t *parent, int i, const char *name, nv_page_t to)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, LV_PCT(100), 62);
    lv_obj_set_style_bg_color(b, T.tile, 0);
    lv_obj_set_style_bg_color(b, T.pressed, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(b, T.border, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_add_event_cb(b, open_cb, LV_EVENT_CLICKED, (void *)(intptr_t)to);
    lv_obj_t *n = label(b, name, T.text);
    lv_obj_set_style_text_font(n, T.font_large, 0);
    lv_obj_align(n, LV_ALIGN_LEFT_MID, 6, 0);
    st_lbl[i] = label(b, "", T.muted);
    lv_label_set_long_mode(st_lbl[i], LV_LABEL_LONG_DOT);
    lv_obj_set_width(st_lbl[i], 470);
    lv_obj_align(st_lbl[i], LV_ALIGN_LEFT_MID, 210, 0);
    lv_obj_t *c = label(b, LV_SYMBOL_RIGHT, T.muted);
    lv_obj_align(c, LV_ALIGN_RIGHT_MID, -6, 0);
}

static void page_list(void)
{
    pend_box = lv_obj_create(body);
    lv_obj_remove_style_all(pend_box);
    lv_obj_set_size(pend_box, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(pend_box, T.yellow, 0);
    lv_obj_set_style_bg_opa(pend_box, LV_OPA_20, 0);
    lv_obj_set_style_radius(pend_box, 8, 0);
    lv_obj_set_style_pad_all(pend_box, 8, 0);
    lv_obj_set_flex_flow(pend_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pend_box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(pend_box, 10, 0);
    pend_lbl = label(pend_box, "", T.text);
    lv_obj_set_flex_grow(pend_lbl, 1);
    lv_label_set_long_mode(pend_lbl, LV_LABEL_LONG_WRAP);
    button(pend_box, "Keep", T.green, keep_cb, (void *)1);
    button(pend_box, "Undo", T.border, keep_cb, NULL);
    lv_obj_add_flag(pend_box, LV_OBJ_FLAG_HIDDEN);

    list_row(body, 0, "Ethernet", NV_ETH);
    list_row(body, 1, "Wi-Fi", NV_WIFI);
    list_row(body, 2, "CAN", NV_CAN);
    list_row(body, 3, "Device name", NV_NAME);
}

static void page_eth(void)
{
    now_lbl = label(body, "", T.muted);
    ip_section(body, &cfg.eth);
}

/* Wi-Fi */

static void role_show(void)
{
    int r = seg_get(role_bm, 3);
    if (r == 1) lv_obj_clear_flag(client_box, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(client_box, LV_OBJ_FLAG_HIDDEN);
    if (r == 2) lv_obj_clear_flag(hotspot_box, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(hotspot_box, LV_OBJ_FLAG_HIDDEN);
    if (r == 0) lv_obj_add_flag(country_row, LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(country_row, LV_OBJ_FLAG_HIDDEN);
    if (r == 1 && !scanning && !lv_obj_get_child_count(scan_list)) ask(true, false, NULL);
}

static void role_cb(lv_event_t *e) { (void)e; role_show(); }

static void sec_show(void)
{
    lv_obj_t *r = lv_obj_get_parent(pw_ta);
    if (seg_get(sec_bm, 2) == 1) lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(r, LV_OBJ_FLAG_HIDDEN);
}

static void sec_cb(lv_event_t *e) { (void)e; sec_show(); }

static void pw_placeholder(void)
{
    const char *s = lv_textarea_get_text(ssid_ta);
    bool saved = cfg.psk[0] && s && !strcmp(s, cfg.ssid);
    lv_textarea_set_placeholder_text(pw_ta, saved ? "saved; leave empty to keep it" : "8 to 63 characters");
}

static void pick_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_current_target(e);
    const char *name = lv_label_get_text(lv_obj_get_child(b, 0));
    bool open = lv_obj_get_user_data(b) != NULL;
    lv_textarea_set_text(ssid_ta, name);
    lv_buttonmatrix_set_button_ctrl(sec_bm, open ? 1 : 0, LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_obj_remove_state(hidden_cb, LV_STATE_CHECKED);
    lv_textarea_set_text(pw_ta, "");
    sec_show();
    pw_placeholder();
    if (!open) kb_show(pw_ta);              /* the password is next */
}

static void scan_cb(lv_event_t *e)
{
    (void)e;
    if (scanning) return;
    ask(true, false, NULL);
    set_text(scan_btn_lbl, "Searching...");
}

static void fill_scan(const char *s)
{
    struct json_object *o = s ? json_tokener_parse(s) : NULL, *arr, *err;
    lv_obj_clean(scan_list);
    if (!o) { label(scan_list, "The search did not work.", T.yellow); return; }
    if (json_object_object_get_ex(o, "error", &err)) label(scan_list, json_object_get_string(err), T.yellow);
    if (json_object_object_get_ex(o, "networks", &arr)) {
        size_t n = json_object_array_length(arr);
        if (!n && !json_object_object_get_ex(o, "error", &err)) label(scan_list, "No networks found.", T.muted);
        for (size_t i = 0; i < n; i++) {
            struct json_object *it = json_object_array_get_idx(arr, i), *v;
            const char *ssid = json_object_object_get_ex(it, "ssid", &v) ? json_object_get_string(v) : "";
            const char *sec = json_object_object_get_ex(it, "security", &v) ? json_object_get_string(v) : "";
            int sig = json_object_object_get_ex(it, "signal", &v) ? json_object_get_int(v) : -100;
            bool open = !strcmp(sec, "open"), ok = open || !strcmp(sec, "wpa") || !strcmp(sec, "wpa2");
            lv_obj_t *b = lv_button_create(scan_list);
            lv_obj_set_size(b, LV_PCT(100), 40);
            lv_obj_set_style_bg_color(b, T.tile, 0);
            lv_obj_set_style_bg_color(b, T.pressed, LV_STATE_PRESSED);
            lv_obj_set_style_bg_color(b, T.tile, LV_STATE_DISABLED);
            lv_obj_set_style_shadow_width(b, 0, 0);
            lv_obj_set_style_radius(b, 0, 0);
            lv_obj_set_user_data(b, open ? (void *)1 : NULL);
            lv_obj_t *l = label(b, ssid, ok ? T.text : T.muted);
            lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
            lv_obj_set_width(l, 300);
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
            char t[48];
            snprintf(t, sizeof(t), "%s, %s", open ? "open" : !strcmp(sec, "wpa") ? "WPA" : !strcmp(sec, "wpa2") ? "WPA2"
                     : !strcmp(sec, "wpa3") ? "WPA3, not supported" : "WEP, not supported", strength(sig));
            lv_obj_align(label(b, t, T.muted), LV_ALIGN_RIGHT_MID, 0, 0);
            if (ok) lv_obj_add_event_cb(b, pick_cb, LV_EVENT_CLICKED, NULL);
            else lv_obj_add_state(b, LV_STATE_DISABLED);
        }
    }
    json_object_put(o);
}

static const char *const ROLE_MAP[] = { "Off", "Join a network", "Hotspot", "" };
static const char *const SEC_MAP[] = { "WPA2", "Open", "" };

static void ssid_cb(lv_event_t *e) { (void)e; pw_placeholder(); }

static void page_wifi(void)
{
    now_lbl = label(body, "", T.muted);
    lv_obj_t *r = row(body, "Use");
    role_bm = seg(r, ROLE_MAP, 3, cfg.wifi == FXN_WIFI_CLIENT ? 1 : cfg.wifi == FXN_WIFI_HOTSPOT ? 2 : 0, role_cb);
    lv_obj_set_width(role_bm, 520);

    client_box = box(body);
    r = row(client_box, "Networks in reach");
    lv_obj_t *sb = button(r, "Search again", T.border, scan_cb, NULL);
    scan_btn_lbl = lv_obj_get_child(sb, 0);
    scan_list = lv_obj_create(client_box);
    lv_obj_remove_style_all(scan_list);
    lv_obj_set_size(scan_list, LV_PCT(100), 160);
    lv_obj_set_style_border_color(scan_list, T.border, 0);
    lv_obj_set_style_border_width(scan_list, 1, 0);
    lv_obj_set_style_radius(scan_list, 6, 0);
    lv_obj_set_style_pad_all(scan_list, 4, 0);
    lv_obj_set_style_pad_row(scan_list, 2, 0);
    lv_obj_set_flex_flow(scan_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(scan_list, LV_DIR_VER);
    ssid_ta = field(client_box, "Network name", cfg.ssid, false, 32, NULL, false);
    lv_obj_add_event_cb(ssid_ta, ssid_cb, LV_EVENT_VALUE_CHANGED, NULL);
    r = row(client_box, "Security");
    sec_bm = seg(r, SEC_MAP, 2, cfg.open ? 1 : 0, sec_cb);
    pw_ta = field(client_box, "Password", "", false, 64, NULL, true);
    pw_placeholder();
    r = row(client_box, "");
    hidden_cb = lv_checkbox_create(r);
    lv_checkbox_set_text(hidden_cb, "Hidden network (not in the list)");
    lv_obj_set_style_text_color(hidden_cb, T.text, 0);
    if (cfg.hidden) lv_obj_add_state(hidden_cb, LV_STATE_CHECKED);
    ip_section(client_box, &cfg.wip);
    sec_show();

    hotspot_box = box(body);
    ap_ssid_ta = field(hotspot_box, "Hotspot name", cfg.ap_ssid, false, 32, NULL, false);
    ap_pw_ta = field(hotspot_box, "Password", "", false, 63, cfg.ap_psk[0] ? "saved; leave empty to keep it" : "8 to 63 characters", true);
    r = row(hotspot_box, "Channel");
    channel_dd = dropdown(r, "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n13", cfg.ap_channel >= 1 && cfg.ap_channel <= 13 ? cfg.ap_channel - 1 : 5);
    label(hotspot_box, "Phones and laptops that join get an address from the device\nand reach its web page at http://192.168.50.1", T.muted);

    country_row = row(body, "Country");
    int sel = -1;
    for (int i = 0; i < N_COUNTRY; i++) if (!strcmp(COUNTRY_CODE[i], cfg.country)) sel = i;
    char opts[sizeof(COUNTRY_NAME) + 8];
    extra_country[0] = '\0';
    if (sel < 0) {                       /* saved on the web with another country */
        snprintf(extra_country, sizeof(extra_country), "%s", cfg.country);
        snprintf(opts, sizeof(opts), "%s\n%s", COUNTRY_NAME, cfg.country);
        sel = N_COUNTRY;
    } else snprintf(opts, sizeof(opts), "%s", COUNTRY_NAME);
    country_dd = dropdown(country_row, opts, sel);
    role_show();
}

static void page_can(void)
{
    can_lbl = label(body, "", T.text);
    label(body, "CAN settings (bit rate, CAN board) come in a later version.", T.muted);
}

static void page_name(void)
{
    name_ta = field(body, "Device name", cfg.hostname, false, 63, NULL, false);
    lv_textarea_set_accepted_chars(name_ta, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-");
    label(body, "How the device shows up on the network: letters, digits and dashes.", T.muted);
}

/* ---------------------------------------------------------------- save */

static void save_cb(lv_event_t *e)
{
    (void)e;
    fxn_config_t c;
    char err[200];
    kb_hide();
    if (cmd_busy) { say("Still applying the last change...", T.yellow); return; }
    fxn_load(fxn_root(), &c);
    if (page == NV_ETH) ip_read(&c.eth);
    if (page == NV_NAME) snprintf(c.hostname, sizeof(c.hostname), "%s", lv_textarea_get_text(name_ta));
    if (page == NV_WIFI) {
        int r = seg_get(role_bm, 3);
        c.wifi = r == 1 ? FXN_WIFI_CLIENT : r == 2 ? FXN_WIFI_HOTSPOT : FXN_WIFI_OFF;
        uint32_t ci = lv_dropdown_get_selected(country_dd);
        snprintf(c.country, sizeof(c.country), "%s", (int)ci < N_COUNTRY ? COUNTRY_CODE[ci] : extra_country);
        if (r == 1) {
            const char *ssid = lv_textarea_get_text(ssid_ta), *pw = lv_textarea_get_text(pw_ta);
            bool same = !strcmp(ssid, c.ssid);
            snprintf(c.ssid, sizeof(c.ssid), "%s", ssid);
            c.open = seg_get(sec_bm, 2) == 1;
            c.hidden = lv_obj_has_state(hidden_cb, LV_STATE_CHECKED);
            if (c.open) c.psk[0] = '\0';
            else if (pw[0]) snprintf(c.psk, sizeof(c.psk), "%s", pw);
            else if (!same) c.psk[0] = '\0';
            ip_read(&c.wip);
        }
        if (r == 2) {
            const char *pw = lv_textarea_get_text(ap_pw_ta);
            snprintf(c.ap_ssid, sizeof(c.ap_ssid), "%s", lv_textarea_get_text(ap_ssid_ta));
            if (pw[0]) snprintf(c.ap_psk, sizeof(c.ap_psk), "%s", pw);
            c.ap_channel = (int)lv_dropdown_get_selected(channel_dd) + 1;
        }
    }
    if (fxn_check(&c, err, sizeof(err)) != 0) { say(err, T.red); return; }
    if (fxn_save(fxn_root(), &c) != 0) { say("The settings could not be saved.", T.red); return; }
    cfg = c;
    ask(false, false, "apply");
    say("Saved. Applying...", T.muted);
}

/* ---------------------------------------------------------------- frame */

static void show_page(nv_page_t p)
{
    static const char *const TITLE[] = { "Network", "Ethernet", "Wi-Fi", "CAN", "Device name" };
    kb_hide();
    page = p;
    fxn_load(fxn_root(), &cfg);
    lv_obj_clean(body);
    memset(st_lbl, 0, sizeof(st_lbl));
    pend_box = pend_lbl = now_lbl = mode_bm = ip_box = role_bm = client_box = hotspot_box = NULL;
    country_row = country_dd = scan_list = scan_btn_lbl = ssid_ta = pw_ta = sec_bm = hidden_cb = NULL;
    ap_ssid_ta = ap_pw_ta = channel_dd = name_ta = can_lbl = NULL;
    memset(ip_ta, 0, sizeof(ip_ta));
    lv_obj_scroll_to_y(body, 0, LV_ANIM_OFF);
    set_text(title, TITLE[p]);
    say("", T.muted);
    if (p == NV_LIST || p == NV_CAN) lv_obj_add_flag(save_btn, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(save_btn, LV_OBJ_FLAG_HIDDEN);
    switch (p) {
    case NV_LIST: page_list(); break;
    case NV_ETH:  page_eth();  break;
    case NV_WIFI: page_wifi(); break;
    case NV_CAN:  page_can();  break;
    case NV_NAME: page_name(); break;
    }
    ask(false, true, NULL);
    nv_update();
}

void nv_open(const nv_theme_t *th, nv_page_t p)
{
    if (root) { show_page(p); return; }
    T = *th;
    root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_color(root, T.bg, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(root, T.font, 0);
    lv_obj_set_style_text_color(root, T.text, 0);
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *head = lv_obj_create(root);
    lv_obj_remove_style_all(head);
    lv_obj_set_size(head, LV_HOR_RES, HEAD_H);
    lv_obj_set_style_border_side(head, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(head, T.border, 0);
    lv_obj_set_style_border_width(head, 1, 0);
    lv_obj_clear_flag(head, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *b = button(head, LV_SYMBOL_LEFT "  Back", T.border, back_cb, NULL);
    lv_obj_align(b, LV_ALIGN_LEFT_MID, 8, 0);
    title = label(head, "", T.text);
    lv_obj_set_style_text_font(title, T.font_large, 0);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 150, 0);

    body = lv_obj_create(root);
    lv_obj_remove_style_all(body);
    lv_obj_set_pos(body, 0, HEAD_H);
    lv_obj_set_size(body, LV_HOR_RES, LV_VER_RES - HEAD_H - FOOT_H);
    lv_obj_set_style_pad_all(body, 14, 0);
    lv_obj_set_style_pad_row(body, 10, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);

    foot = lv_obj_create(root);
    lv_obj_remove_style_all(foot);
    lv_obj_set_size(foot, LV_HOR_RES, FOOT_H);
    lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_border_side(foot, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(foot, T.border, 0);
    lv_obj_set_style_border_width(foot, 1, 0);
    lv_obj_clear_flag(foot, LV_OBJ_FLAG_SCROLLABLE);
    msg = label(foot, "", T.muted);
    lv_label_set_long_mode(msg, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(msg, 620);
    lv_obj_align(msg, LV_ALIGN_LEFT_MID, 14, 0);
    save_btn = button(foot, LV_SYMBOL_OK "  Save", T.accent, save_cb, NULL);
    lv_obj_align(save_btn, LV_ALIGN_RIGHT_MID, -10, 0);

    kb = lv_keyboard_create(root);
    lv_obj_set_size(kb, LV_HOR_RES, KB_H);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_event_cb(kb, kb_cb, LV_EVENT_ALL, NULL);
    lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);

    show_page(p);
}

bool nv_is_open(void) { return root != NULL; }

void nv_update(void)
{
    static unsigned tick;
    char b[160];
    if (!root) return;
    if (++tick % STATUS_EVERY == 0) ask(false, true, NULL);

    char *s = take(&status_out);
    if (s) { parse_status(s); free(s); }
    s = take(&scan_out);
    if (s) {
        if (scan_list) fill_scan(s);
        free(s);
    }
    if (scan_btn_lbl) set_text(scan_btn_lbl, scanning ? "Searching..." : "Search again");

    pthread_mutex_lock(&mx);
    int rc = cmd_rc;
    char done[16];
    snprintf(done, sizeof(done), "%s", cmd_done_name);
    cmd_rc = -2;
    pthread_mutex_unlock(&mx);
    if (rc != -2) {
        if (!strcmp(done, "apply")) say(rc == 0 ? "Applied." : "Saved, but not applied everywhere; see the state above.", rc == 0 ? T.green : T.yellow);
        else if (!strcmp(done, "keep")) say(rc == 0 ? "The new settings are kept." : "Could not keep them.", rc == 0 ? T.green : T.red);
        else say(rc == 0 ? "The previous settings are back." : "Could not go back.", rc == 0 ? T.green : T.red);
        ask(false, true, NULL);
    }

    lv_color_t c;
    if (st_lbl[0]) {
        c = eth_state(b, sizeof(b));
        char line[200];
        snprintf(line, sizeof(line), "%s address, %s", cfg.eth.dhcp ? "Automatic" : "Fixed", b);
        set_text(st_lbl[0], line);
        lv_obj_set_style_text_color(st_lbl[0], c, 0);
        c = wifi_state(b, sizeof(b));
        set_text(st_lbl[1], b);
        lv_obj_set_style_text_color(st_lbl[1], c, 0);
        set_text(st_lbl[2], !ws.known ? "..." : ws.can[0] ? ws.can : "no CAN board found");
        lv_obj_set_style_text_color(st_lbl[2], ws.can[0] ? T.text : T.muted, 0);
        set_text(st_lbl[3], cfg.hostname);
    }
    if (pend_box) {
        long left = fxn_pending_left(fxn_root());
        if (left > 0) {
            snprintf(b, sizeof(b), "New settings from the web page. Keep them? Otherwise they are undone in %ld:%02ld.", left / 60, left % 60);
            set_text(pend_lbl, b);
            lv_obj_clear_flag(pend_box, LV_OBJ_FLAG_HIDDEN);
        } else lv_obj_add_flag(pend_box, LV_OBJ_FLAG_HIDDEN);
    }
    if (now_lbl && page == NV_ETH) {
        c = eth_state(b, sizeof(b));
        char line[200];
        snprintf(line, sizeof(line), "Now: %s", b);
        set_text(now_lbl, line);
        lv_obj_set_style_text_color(now_lbl, c, 0);
    }
    if (now_lbl && page == NV_WIFI) {
        c = wifi_state(b, sizeof(b));
        char line[200];
        snprintf(line, sizeof(line), "Now: %s", b);
        set_text(now_lbl, line);
        lv_obj_set_style_text_color(now_lbl, c, 0);
    }
    if (can_lbl) set_text(can_lbl, !ws.known ? "..." : ws.can[0] ? ws.can : "No CAN board found.");
}

void nv_summary(char *value, size_t vn, char *sub, size_t sn)
{
    fxn_config_t c;
    fxn_load(fxn_root(), &c);
    char ip[16];
    if (!if_ipv4("eth0", ip, sizeof(ip), NULL, 0)) snprintf(ip, sizeof(ip), "no address");
    snprintf(value, vn, "%s", ip);
    snprintf(sub, sn, "%s, Wi-Fi %s", c.eth.dhcp ? "automatic" : "fixed",
             c.wifi == FXN_WIFI_CLIENT ? c.ssid : c.wifi == FXN_WIFI_HOTSPOT ? "hotspot" : "off");
}

void nv_status(nv_status_t *s)
{
    fxn_config_t c;
    memset(s, 0, sizeof(*s));
    fxn_load(fxn_root(), &c);
    s->eth_link = read_int("/sys/class/net/eth0/carrier") == 1;
    if (!if_ipv4("eth0", s->eth_ip, sizeof(s->eth_ip), NULL, 0)) s->eth_ip[0] = '\0';
    s->wifi = (int)c.wifi;
    if (c.wifi == FXN_WIFI_OFF || !if_ipv4("wlan0", s->wifi_ip, sizeof(s->wifi_ip), NULL, 0)) s->wifi_ip[0] = '\0';
    snprintf(s->ssid, sizeof(s->ssid), "%s", c.ssid);
    snprintf(s->name, sizeof(s->name), "%s", c.hostname[0] ? c.hostname : FXN_HOSTNAME);
}
