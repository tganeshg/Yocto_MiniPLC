/**
 * @file menu.c
 *
 * FlexiDon iX touchscreen, 800 x 480:
 *   - status bar on top (BAR_H): logo, name, Ethernet, Wi-Fi, PLC state, clock
 *   - side menu on the left (RAIL_W): an lv_tabview with its tab bar on the left
 *   - every page is cards with rows of name and value; a tag's value always comes
 *     with its quality (good, stale, bad)
 * Protocols is one page; a drop-down at its top picks Modbus or DLMS.
 */

#include "menu.h"
#include <lvgl/lvgl_private.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/sysinfo.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <mdcu_pool.h>
#include <mdcu_tag.h>
#include <mdcu_regmap.h>
#include "mqtt_view.h"
#include "flexidon_about.h"
#include "net_view.h"
#include "screens_view.h"

/*********************
 *      DEFINES
 *********************/
#define BAR_H       40                  /* status bar */
#define RAIL_W      84                  /* side menu */
#define PAGE_W      (800 - RAIL_W)      /* 716 */
#define PAGE_H      (480 - BAR_H)       /* 440 */
#define PAD         10
#define GAP         8

#define THEME_FILE        "/tmp/theme.txt"

#define VIEW_UPDATE_SEC   1
#define PLC_UPDATE_MS     200
#define PLC_MODE_CLOSE_MS 30000         /* the mode dialog closes by itself when untouched */
#define PROTO_ROWS        16            /* values listed per protocol (the card scrolls) */

/* Overview device card: placeholders until wired to firmware/API (as before). */
#define DEV_MODEL   "FXD-iX-R1"
#define DEV_FW      "v0.4.1"
#define DEV_UI      "v0.1.0"
#define DEV_SERIAL  "FX24-000137"
#define COL_MEM_HEX 0x7a63e0                    /* memory gauge (violet), as the web */

/* Palette, switchable between dark and light (theme_apply). */
static lv_color_t COL_BG_SCREEN;
static lv_color_t COL_BG_HEADER;
static lv_color_t COL_BG_TABBAR;
static lv_color_t COL_BG_TAB_ACT;
static lv_color_t COL_TILE_BG;
static lv_color_t COL_TILE_BORDER;
static lv_color_t COL_TILE_PRESSED;
static lv_color_t COL_LINE;             /* between rows */
static lv_color_t COL_ACCENT;
static lv_color_t COL_TEXT;
static lv_color_t COL_TEXT_MUTED;
static lv_color_t COL_LED_GREEN;
static lv_color_t COL_LED_YELLOW;
static lv_color_t COL_LED_RED;
static lv_color_t COL_LED_OFF;

static bool theme_dark = true;

/**********************
 *      TYPEDEFS
 **********************/
/* One line of a card: [dot] name ............ value [chip] */
typedef struct {
    lv_obj_t *root, *dot, *key, *val, *chip;
} row_t;

/* A card; title row has a small text and a chip on the right. */
typedef struct {
    lv_obj_t *root, *right, *chip;
} card_t;

/* One protocol on the Protocols page. */
typedef struct {
    lv_obj_t *panel, *status, *kind, *none;
    row_t     info[4];
    row_t     tag[PROTO_ROWS];
} proto_page_t;

/* One MQTT service on the IoT page. */
typedef struct {
    card_t    c;
    lv_obj_t *status, *sub;
    row_t     broker, topic, sent, waiting, dropped, last;
} iot_card_t;

/**********************
 *  STATIC VARIABLES
 **********************/
static const lv_font_t *font_large;     /* 24 */
static const lv_font_t *font_normal;    /* 16 */
static const lv_font_t *font_small;     /* 14 */

static lv_style_t style_card;
static lv_style_t style_tile;            /* Overview cards, as before */
static lv_style_t style_tile_title;

static MAIN_MENU mMenu[mm_count] = {
    { mm_overview_id,  "Overview",  LV_SYMBOL_HOME     },
    { mm_plc_id,       "PLC",       LV_SYMBOL_CHARGE   },
    { mm_screens_id,   "Screens",   LV_SYMBOL_IMAGE    },
    { mm_protocols_id, "Protocols", LV_SYMBOL_SHUFFLE  },
    { mm_iot_id,       "IoT",       LV_SYMBOL_UPLOAD   },
    { mm_settings_id,  "Settings",  LV_SYMBOL_SETTINGS },
    { mm_about_id,     "About",     LV_SYMBOL_FILE     }
};

static MAIN_MENU_INST mmInst;
static lv_obj_t *tabview = NULL;
static lv_obj_t *tab_pages[mm_count];

static nv_status_t net_now;             /* read once a second for the status bar */

/* Status bar */
static lv_obj_t *bar_lan, *bar_wifi, *bar_plc, *bar_time, *bar_date;

/* Overview (as before the new layout): device card, arc gauges, network and protocol strip */
typedef struct {
    lv_obj_t *arc;
    lv_obj_t *value;   /* big number in the ring centre */
    lv_obj_t *unit;    /* small unit under the number   */
} gauge_t;
static gauge_t   ov_g_load, ov_g_temp, ov_g_mem;
static lv_obj_t *ov_dev_vals = NULL;   /* device card values (incl. live uptime) */
static lv_obj_t *ov_net_vals = NULL;   /* network 4-row values label */
static lv_obj_t *ov_net_led  = NULL;   /* LAN link status LED */

/* PLC page */
static lv_obj_t *pl_dot, *pl_state, *pl_sub, *pl_run, *pl_stop, *pl_reset;
static row_t     pl_di[PV_IO], pl_do[PV_IO];
static row_t     pl_cycle, pl_scan, pl_scan_max, pl_late, pl_missed, pl_math;

/* PLC mode dialog (Run, Stop, Reset on the PLC page); all NULL while closed */
static lv_obj_t *pm_root, *pm_now, *pm_run, *pm_run_lbl, *pm_stop, *pm_stop_lbl, *pm_msg;

/* Protocols page: [0] Modbus, [1] DLMS. The choice stays while the HMI runs. */
static lv_obj_t     *pr_dd, *pr_chip;
static proto_page_t  pp[2];
static uint32_t      proto_sel = 0;
static const char   *proto_name[2] = { "Modbus", "DLMS" };

/* IoT page: [0] JSON, [1] Sparkplug B */
static iot_card_t iot[2];

/* Settings and About */
static row_t st_network, st_theme, ab_ip;
static lv_obj_t *st_dark, *st_light;

static uint32_t last_update_time = 0;

/**********************
 *   STATIC PROTOTYPES
 **********************/
static void theme_apply(bool dark);
static void theme_save(bool dark);
static bool theme_load(void);
static void ui_build(void);
static void ui_rebuild(void);
static void styles_init(void);

static void overview_update(void);
static void plc_update(void);
static void plc_mode_open_cb(lv_event_t *e);
static void protocols_update(void);
static void iot_update(void);
static void settings_update(void);
static void about_update(void);
static void bar_update(void);

static void tabview_event_cb(lv_event_t *e);
static void theme_toggle_event_cb(lv_event_t *e);
static void network_open_cb(lv_event_t *e);

/**********************
 *   STATIC FUNCTIONS
 **********************/

static int read_cpu_temperature_c(float *temp_c)
{
    FILE *f = fopen("/sys/class/thermal/thermal_zone0/temp", "r");
    if (f == NULL) return -1;
    long milli_c = 0;
    if (fscanf(f, "%ld", &milli_c) != 1) { fclose(f); return -1; }
    fclose(f);
    *temp_c = (float)milli_c / 1000.0f;
    return 0;
}

/* Parse the IPv4 default gateway from /proc/net/route.
 * The Gateway field is stored as a little-endian hex string. */
/* CPU time used since the last call, in percent; -1 = not known yet. Not the load
 * average: that counts waiting tasks and reads near 1 when tasks wake on the tick,
 * as the PLC scan does. */
static int read_cpu_load_pct(void)
{
    static unsigned long long last_busy, last_all;
    unsigned long long v[8] = {0}, all = 0, busy;
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return -1;
    int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                   &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
    fclose(f);
    if (n < 4) return -1;
    for (int i = 0; i < 8; i++) all += v[i];
    busy = all - v[3] - v[4];                       /* idle, iowait */
    int pct = last_all && all > last_all && busy >= last_busy ? (int)((busy - last_busy) * 100ULL / (all - last_all)) : -1;
    last_busy = busy;
    last_all  = all;
    return pct;
}

/* Memory in use, %: MemTotal - MemAvailable (cache the kernel can drop is not
 * counted, same as the web Overview). -1 if /proc/meminfo cannot be read. */
static int read_mem_used_pct(void)
{
    char line[128];
    long long v, total = -1, avail = -1;
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "MemTotal: %lld kB", &v) == 1) total = v;
        else if (sscanf(line, "MemAvailable: %lld kB", &v) == 1) avail = v;
    }
    fclose(f);
    if (total <= 0 || avail < 0 || avail > total) return -1;
    return (int)(((total - avail) * 100 + total / 2) / total);
}


static int read_default_gateway(char *out, size_t len)
{
    FILE *f = fopen("/proc/net/route", "r");
    if (!f) return -1;
    char line[256];
    /* skip header */
    if (!fgets(line, sizeof(line), f)) { fclose(f); return -1; }
    while (fgets(line, sizeof(line), f)) {
        char iface[32];
        unsigned long dest = 0, gw = 0, flags = 0;
        if (sscanf(line, "%31s %lx %lx %lx", iface, &dest, &gw, &flags) >= 4) {
            if (dest == 0 && (flags & 0x2)) {     /* RTF_GATEWAY */
                snprintf(out, len, "%lu.%lu.%lu.%lu",
                         (gw >>  0) & 0xff,
                         (gw >>  8) & 0xff,
                         (gw >> 16) & 0xff,
                         (gw >> 24) & 0xff);
                fclose(f);
                return 0;
            }
        }
    }
    fclose(f);
    return -1;
}

/* Find first global IPv4 address (skip loopback / link-local).
 * Also returns the interface name in `iface_out` (may be NULL). */
static int read_primary_ipv4(char *ip_out, size_t ip_len,
                             char *iface_out, size_t iface_len)
{
    struct ifaddrs *ifa = NULL, *p;
    if (getifaddrs(&ifa) != 0) return -1;
    int ret = -1;
    for (p = ifa; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        if ((p->ifa_flags & 0x1 /* IFF_UP */) == 0) continue;
        struct sockaddr_in *sin = (struct sockaddr_in *)p->ifa_addr;
        uint32_t a = ntohl(sin->sin_addr.s_addr);
        if ((a >> 24) == 127) continue;          /* loopback 127/8 */
        if ((a & 0xFFFF0000) == 0xA9FE0000) continue; /* link-local 169.254/16 */
        inet_ntop(AF_INET, &sin->sin_addr, ip_out, ip_len);
        if (iface_out && iface_len && p->ifa_name)
            snprintf(iface_out, iface_len, "%s", p->ifa_name);
        ret = 0;
        break;
    }
    freeifaddrs(ifa);
    return ret;
}

/* operstate from /sys/class/net/<iface>/operstate: "up", "down", "unknown" */
static int read_link_state(const char *iface, char *out, size_t len)
{
    char path[128];
    snprintf(path, sizeof(path), "/sys/class/net/%s/operstate", iface);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (!fgets(out, len, f)) { fclose(f); return -1; }
    fclose(f);
    out[strcspn(out, "\n")] = 0;
    /* uppercase the first character so "up" → "UP" reads as a status */
    for (char *c = out; *c; c++) {
        if (*c >= 'a' && *c <= 'z') *c -= 32;
    }
    return 0;
}

/* carrier (cable plugged in) from /sys/class/net/<iface>/carrier: 1/0 */
static int read_link_carrier(const char *iface)
{
    char path[128];
    snprintf(path, sizeof(path), "/sys/class/net/%s/carrier", iface);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    int v = 0;
    if (fscanf(f, "%d", &v) != 1) { fclose(f); return -1; }
    fclose(f);
    return v;
}

/* First *useful* nameserver from /etc/resolv.conf.
 * Prefers a non-loopback entry; falls back to the first if all are loopback. */
static int read_dns_server(char *out, size_t len)
{
    FILE *f = fopen("/etc/resolv.conf", "r");
    if (!f) return -1;
    char line[256];
    char first[64] = {0};
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "nameserver", 10) != 0) continue;
        const char *p = line + 10;
        while (*p == ' ' || *p == '\t') p++;
        char ip[64] = {0};
        size_t i = 0;
        while (*p && *p != ' ' && *p != '\n' && i + 1 < sizeof(ip)) ip[i++] = *p++;
        ip[i] = 0;
        if (!ip[0]) continue;
        if (!first[0]) snprintf(first, sizeof(first), "%s", ip);
        /* prefer a non-loopback */
        if (strcmp(ip, "127.0.0.1") != 0 && strcmp(ip, "::1") != 0) {
            snprintf(out, len, "%s", ip);
            fclose(f);
            return 0;
        }
    }
    fclose(f);
    if (first[0]) { snprintf(out, len, "%s", first); return 0; }
    return -1;
}

/*****************************
 *      THEME (dark/light)
 *****************************/
static void theme_apply(bool dark)
{
    theme_dark = dark;
    if (dark) {
        COL_BG_SCREEN    = lv_color_hex(0x12151a);
        COL_BG_HEADER    = lv_color_hex(0x1a1d23);
        COL_BG_TABBAR    = lv_color_hex(0x161a20);
        COL_BG_TAB_ACT   = lv_color_hex(0x1d2633);
        COL_TILE_BG      = lv_color_hex(0x1c2028);
        COL_TILE_BORDER  = lv_color_hex(0x2c323c);
        COL_TILE_PRESSED = lv_color_hex(0x2a3340);
        COL_LINE         = lv_color_hex(0x262b33);
        COL_ACCENT       = lv_color_hex(0x3b9eff);
        COL_TEXT         = lv_color_hex(0xe6e8ee);
        COL_TEXT_MUTED   = lv_color_hex(0x8a92a0);
        COL_LED_OFF      = lv_color_hex(0x4a515c);
    } else {
        COL_BG_SCREEN    = lv_color_hex(0xeef1f5);
        COL_BG_HEADER    = lv_color_hex(0xffffff);
        COL_BG_TABBAR    = lv_color_hex(0xffffff);
        COL_BG_TAB_ACT   = lv_color_hex(0xe8f0fa);
        COL_TILE_BG      = lv_color_hex(0xffffff);
        COL_TILE_BORDER  = lv_color_hex(0xd8dde4);
        COL_TILE_PRESSED = lv_color_hex(0xdce6f2);
        COL_LINE         = lv_color_hex(0xe6e9ee);
        COL_ACCENT       = lv_color_hex(0x1565c0);
        COL_TEXT         = lv_color_hex(0x1a1d23);
        COL_TEXT_MUTED   = lv_color_hex(0x6b7280);
        COL_LED_OFF      = lv_color_hex(0xb8bec8);
    }
    /* status colors the same on both themes */
    COL_LED_GREEN  = lv_color_hex(0x4caf50);
    COL_LED_YELLOW = lv_color_hex(0xf0a030);
    COL_LED_RED    = lv_color_hex(0xf44336);
}

static void theme_save(bool dark)
{
    FILE *f = fopen(THEME_FILE, "w");
    if (!f) return;
    fputs(dark ? "dark\n" : "light\n", f);
    fclose(f);
}

static bool theme_load(void)
{
    FILE *f = fopen(THEME_FILE, "r");
    if (!f) return true; /* default = dark */
    char buf[16] = {0};
    if (!fgets(buf, sizeof(buf), f)) { fclose(f); return true; }
    fclose(f);
    return strncmp(buf, "light", 5) != 0;
}

static void styles_init(void)
{
    lv_style_init(&style_card);
    lv_style_set_bg_color(&style_card, COL_TILE_BG);
    lv_style_set_bg_opa(&style_card, LV_OPA_COVER);
    lv_style_set_border_color(&style_card, COL_TILE_BORDER);
    lv_style_set_border_width(&style_card, 1);
    lv_style_set_radius(&style_card, 8);
    lv_style_set_pad_hor(&style_card, 12);
    lv_style_set_pad_ver(&style_card, 8);
    lv_style_set_text_color(&style_card, COL_TEXT);
    lv_style_set_text_font(&style_card, font_normal);

    lv_style_init(&style_tile);
    lv_style_set_bg_color(&style_tile, COL_TILE_BG);
    lv_style_set_bg_opa(&style_tile, LV_OPA_COVER);
    lv_style_set_border_color(&style_tile, COL_TILE_BORDER);
    lv_style_set_border_width(&style_tile, 1);
    lv_style_set_radius(&style_tile, 8);
    lv_style_set_pad_all(&style_tile, 10);
    lv_style_set_text_color(&style_tile, COL_TEXT);

    lv_style_init(&style_tile_title);
    lv_style_set_text_color(&style_tile_title, COL_TEXT_MUTED);
    lv_style_set_text_font(&style_tile_title, font_normal);
}

/*****************************
 *     BUILDING BLOCKS
 *****************************/
/* A plain container: no style, no scrolling, not touchable. */
static lv_obj_t *ui_box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

/* Children side by side (row) or one under the other, centered across. */
static void flex(lv_obj_t *o, lv_flex_flow_t flow, lv_flex_align_t main, int32_t gap)
{
    lv_obj_set_flex_flow(o, flow);
    lv_obj_set_flex_align(o, main, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(o, gap, 0);
    lv_obj_set_style_pad_row(o, gap, 0);
}

static lv_obj_t *ui_label(lv_obj_t *parent, const char *txt, const lv_font_t *f, lv_color_t c)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_label_set_text(l, txt);
    return l;
}

/* Redraw only where something changed. */
static void ui_text(lv_obj_t *l, const char *t)
{
    if (l && strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

static void set_text_col(lv_obj_t *l, lv_color_t c)
{
    if (l && !lv_color_eq(lv_obj_get_style_text_color(l, 0), c)) lv_obj_set_style_text_color(l, c, 0);
}

static void set_bg(lv_obj_t *o, lv_color_t c)
{
    if (o && !lv_color_eq(lv_obj_get_style_bg_color(o, 0), c)) lv_obj_set_style_bg_color(o, c, 0);
}

static void show(lv_obj_t *o, bool on)
{
    if (!o || on != lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *dot_create(lv_obj_t *parent, int32_t d)
{
    lv_obj_t *o = ui_box(parent);
    lv_obj_set_size(o, d, d);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(o, COL_LED_OFF, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

/* A small rounded state label: "good", "Running", ... Hidden while empty. */
static lv_obj_t *chip_create(lv_obj_t *parent)
{
    lv_obj_t *l = ui_label(parent, "", font_small, COL_TEXT_MUTED);
    lv_obj_set_style_pad_hor(l, 8, 0);
    lv_obj_set_style_pad_ver(l, 2, 0);
    lv_obj_set_style_radius(l, 10, 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_20, 0);
    lv_obj_set_style_bg_color(l, COL_LED_OFF, 0);
    lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
    return l;
}

/* col: one of the COL_LED_*; text "" hides it. */
static void chip_set(lv_obj_t *c, const char *txt, lv_color_t col)
{
    if (!c) return;
    show(c, txt[0] != '\0');
    if (!txt[0]) return;
    ui_text(c, txt);
    set_bg(c, col);
    set_text_col(c, lv_color_eq(col, COL_LED_OFF) ? COL_TEXT_MUTED : col);
}

/* A card at x, y; children go one under the other. title NULL: no title row. */
static card_t card_create(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, const char *title)
{
    card_t c = { 0 };
    c.root = lv_obj_create(parent);
    lv_obj_remove_style_all(c.root);
    lv_obj_add_style(c.root, &style_card, 0);
    lv_obj_set_size(c.root, w, h);
    lv_obj_set_pos(c.root, x, y);
    lv_obj_clear_flag(c.root, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(c.root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(c.root, 0, 0);
    if (title) {
        lv_obj_t *hd = ui_box(c.root);
        lv_obj_set_size(hd, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_bottom(hd, 2, 0);
        flex(hd, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_SPACE_BETWEEN, 8);
        ui_label(hd, title, font_small, COL_TEXT_MUTED);
        lv_obj_t *r = ui_box(hd);
        lv_obj_set_size(r, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        flex(r, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, 8);
        c.right = ui_label(r, "", font_small, COL_TEXT_MUTED);
        c.chip  = chip_create(r);
    }
    return c;
}

/* A row of name and value, with a status dot in front when dot. */
static row_t row_create(lv_obj_t *parent, const char *key, bool dot)
{
    row_t r = { 0 };
    r.root = ui_box(parent);
    lv_obj_set_size(r.root, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_ver(r.root, 6, 0);
    lv_obj_set_style_border_side(r.root, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(r.root, COL_LINE, 0);
    lv_obj_set_style_border_width(r.root, 1, 0);
    flex(r.root, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_SPACE_BETWEEN, 8);

    lv_obj_t *l = ui_box(r.root);
    lv_obj_set_size(l, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    flex(l, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, 8);
    if (dot) r.dot = dot_create(l, 10);
    r.key = ui_label(l, key, font_normal, COL_TEXT_MUTED);

    lv_obj_t *v = ui_box(r.root);
    lv_obj_set_size(v, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    flex(v, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, 8);
    r.val  = ui_label(v, "--", font_normal, COL_TEXT);
    r.chip = chip_create(v);
    return r;
}

static void row_set(row_t *r, const char *val)
{
    ui_text(r->val, val);
}

static void row_dot(row_t *r, lv_color_t c)
{
    set_bg(r->dot, c);
}

/* No line under it (a bar follows, or it is the last). */
static void row_flat(row_t *r)
{
    lv_obj_set_style_border_width(r->root, 0, 0);
}

/* A tag's value and quality in a row, named name. Its last good value stays
 * shown when it is stale or bad, dimmed. Knows nothing about protocols. */
static void row_tag(row_t *r, const mdcu_tag_ref_t *ref, const char *name)
{
    mdcu_tag_val_t  v;
    mdcu_tag_desc_t d;
    char val[64] = "--", q[32] = "no data";
    lv_color_t qc = COL_LED_OFF, vc = COL_TEXT_MUTED;

    if (ref && mdcu_tag_desc(ref, &d) == 0 && mdcu_tag_read(ref, 0, &v) == 0) {
        if (v.age_ms != MDCU_TAG_NEVER) {
            if (v.type == MDCU_TT_STR)       snprintf(val, sizeof(val), "%.40s", v.str);
            else if (v.type == MDCU_TT_BOOL) snprintf(val, sizeof(val), "%s", v.raw.u ? "ON" : "OFF");
            else                             snprintf(val, sizeof(val), "%.7g %s", v.value, d.unit);
        }
        unsigned age = v.age_ms / 1000U;
        switch (v.quality) {
        case MDCU_Q_GOOD:
            snprintf(q, sizeof(q), "good");
            qc = COL_LED_GREEN;
            vc = COL_TEXT;
            break;
        case MDCU_Q_STALE:
            if (age < 120) snprintf(q, sizeof(q), "stale %u s", age);
            else           snprintf(q, sizeof(q), "stale %u min", age / 60U);
            qc = COL_LED_YELLOW;
            break;
        case MDCU_Q_BAD:
            snprintf(q, sizeof(q), "%s",
                     v.reason == MDCU_R_NO_CONNECTION ? "no connection" :
                     v.reason == MDCU_R_REJECTED      ? "refused" :
                     v.reason == MDCU_R_BAD_TYPE      ? "wrong type" :
                     v.reason == MDCU_R_OUT_OF_RANGE  ? "out of range" : "bad");
            qc = COL_LED_RED;
            break;
        default:
            snprintf(q, sizeof(q), "waiting");
        }
    }
    char k[40];
    snprintf(k, sizeof(k), "%.36s", name);
    ui_text(r->key, k);
    row_set(r, val);
    set_text_col(r->val, vc);
    chip_set(r->chip, q, qc);
}

/* "12 s ago", "5 min ago", "never" from an epoch, into buf. */
static const char *ago(uint32_t epoch, char *buf, size_t n)
{
    if (!epoch) return "never";
    long d = (long)time(NULL) - (long)epoch;
    if (d < 2) snprintf(buf, n, "just now");
    else if (d < 60) snprintf(buf, n, "%ld s ago", d);
    else if (d < 3600) snprintf(buf, n, "%ld min ago", d / 60);
    else if (d < 86400) snprintf(buf, n, "%ld h ago", d / 3600);
    else snprintf(buf, n, "%ld d ago", d / 86400);
    return buf;
}

/* Levels of a state: 0 ok, 1 on its way, 2 fault, 3 off / not set up. */
static lv_color_t level_col(int s)
{
    return s == 0 ? COL_LED_GREEN : s == 1 ? COL_LED_YELLOW : s == 2 ? COL_LED_RED : COL_LED_OFF;
}

/* Modbus: state text into st; *kind "Modbus TCP master" or RTU. */
static int modbus_state(char *st, size_t n, const char **kind)
{
    mb_conn_t c;
    *kind = "Modbus master";
    if (mv_get_conn(&c) != 0) { snprintf(st, n, "Not set up"); return 3; }
    *kind = c.xport == MB_XPORT_RTU ? "Modbus RTU master" : "Modbus TCP master";
    bool cfg = mv_read_count() > 0 || (c.xport == MB_XPORT_RTU ? c.serial_port[0] != '\0' : c.ip_address[0] != '\0');
    if (!cfg)                              { snprintf(st, n, "Not set up");     return 3; }
    if (!c.enabled)                        { snprintf(st, n, "Disabled");       return 3; }
    if (c.connected)                       { snprintf(st, n, "Connected");      return 0; }
    if (!mv_poller_running())              { snprintf(st, n, "Poller stopped"); return 2; }
    snprintf(st, n, "Connecting");
    return 1;
}

static int dlms_state(char *st, size_t n)
{
    dlc_conn_t c;
    if (dv_get_conn(&c) != 0 || (dv_read_count() == 0 && c.ip_address[0] == '\0')) {
        snprintf(st, n, "Not set up");
        return 3;
    }
    if (!c.enabled)            { snprintf(st, n, "Disabled");       return 3; }
    if (dv_is_connected())     { snprintf(st, n, "Connected");      return 0; }
    if (!dv_poller_running())  { snprintf(st, n, "Poller stopped"); return 2; }
    snprintf(st, n, "Connecting");
    return 1;
}

/* One MQTT service; level as above. */
static int mqtt_state(const mqtt_view_t *v, char *st, size_t n)
{
    if (!v->enabled)  { snprintf(st, n, "%s", v->configured ? "Disabled" : "Not set up"); return 3; }
    if (!v->running)  { snprintf(st, n, "Not running"); return 2; }
    if (v->connected) { snprintf(st, n, "Connected");   return 0; }
    snprintf(st, n, "%s", mqv_err_text(v->err));
    return v->err ? 2 : 1;
}

/* PLC state: text and level. */
static int plc_state_of(const plc_view_t *p, const char **txt)
{
    if (!p->alive)     { *txt = "Not running"; return 2; }
    if (p->state == 1) { *txt = "Running";     return 0; }
    if (p->state == 2) { *txt = "Fault";       return 2; }
    *txt = "Stopped";
    return 3;
}

/*****************************
 *        STATUS BAR
 *****************************/
static void bar_create(lv_obj_t *scr)
{
    lv_obj_t *b = ui_box(scr);
    lv_obj_set_size(b, LV_HOR_RES, BAR_H);
    lv_obj_set_pos(b, 0, 0);
    lv_obj_set_style_bg_color(b, COL_BG_HEADER, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(b, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(b, COL_TILE_BORDER, 0);
    lv_obj_set_style_border_width(b, 1, 0);

    lv_obj_t *logo = lv_image_create(b);
    LV_IMAGE_DECLARE(flexidon_logo);
    lv_image_set_src(logo, &flexidon_logo);
    lv_image_set_scale(logo, 160);                  /* 40 x 48 -> 25 x 30 */
    lv_obj_align(logo, LV_ALIGN_LEFT_MID, 10, 0);

    /* "FlexiDon iX", Don in the accent color */
    lv_obj_t *n = ui_box(b);
    lv_obj_set_size(n, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    flex(n, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, 0);
    lv_obj_align(n, LV_ALIGN_LEFT_MID, 56, 0);
    ui_label(n, "Flexi", font_large, COL_TEXT);
    ui_label(n, "Don", font_large, COL_ACCENT);
    ui_label(n, " iX", font_large, COL_TEXT);

    lv_obj_t *r = ui_box(b);
    lv_obj_set_size(r, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    flex(r, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, 14);
    lv_obj_align(r, LV_ALIGN_RIGHT_MID, -12, 0);
    bar_lan  = ui_label(r, "LAN", font_small, COL_LED_OFF);
    bar_wifi = ui_label(r, LV_SYMBOL_WIFI, font_normal, COL_LED_OFF);
    bar_plc  = chip_create(r);
    bar_time = ui_label(r, "--:--:--", font_normal, COL_TEXT);
    bar_date = ui_label(r, "", font_small, COL_TEXT_MUTED);
}

static void bar_update(void)
{
    time_t now = time(NULL);
    struct tm tmv;
    char buf[32];
    if (localtime_r(&now, &tmv)) {
        strftime(buf, sizeof(buf), "%H:%M:%S", &tmv);
        ui_text(bar_time, buf);
        strftime(buf, sizeof(buf), "%d %b %Y", &tmv);
        ui_text(bar_date, buf);
    }
    /* Ethernet: green with an address, yellow cable in but no address */
    set_text_col(bar_lan, net_now.eth_ip[0] ? COL_LED_GREEN : net_now.eth_link ? COL_LED_YELLOW : COL_LED_OFF);
    /* Wi-Fi (network or hotspot): green up, yellow switched on but not up */
    set_text_col(bar_wifi, net_now.wifi == 0 ? COL_LED_OFF : net_now.wifi_ip[0] ? COL_LED_GREEN : COL_LED_YELLOW);

    plc_view_t p;
    pv_get(&p);
    const char *t;
    int s = plc_state_of(&p, &t);
    chip_set(bar_plc, !p.alive ? "PLC OFF" : p.state == 1 ? "PLC RUN" : p.state == 2 ? "PLC FAULT" : "PLC STOP",
             level_col(s));
}

/*****************************
 *          OVERVIEW
 *****************************/
/* The Overview as before the new layout (2026-12-18: kept as it was), fitted to the
 * 716 px page. */
/* State of one MQTT service: 0 ok, 1 connecting, 2 error / not running; text into st. */
static int link_state(const mqtt_view_t *v, char *st, size_t n)
{
    if (!v->running)  { snprintf(st, n, "Not running"); return 2; }
    if (v->connected) { snprintf(st, n, "Connected");   return 0; }
    snprintf(st, n, "%s", mqv_err_text(v->err));
    return v->err ? 2 : 1;
}

static lv_color_t led_of(int s)
{
    return s == 0 ? COL_LED_GREEN : s == 1 ? COL_LED_YELLOW : COL_LED_RED;
}

/* ---- Overview widgets (arc gauges + cards) ------------------------- */
static gauge_t create_gauge(lv_obj_t *parent, int32_t x, int32_t y,
                            int32_t w, int32_t h, const char *label,
                            const char *unit, lv_color_t color)
{
    gauge_t g = { 0 };

    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_add_style(card, &style_tile, 0);
    lv_obj_set_size(card, w, h);
    lv_obj_set_pos(card, x, y);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *arc = lv_arc_create(card);
    lv_obj_set_size(arc, 116, 116);
    lv_obj_align(arc, LV_ALIGN_TOP_MID, 0, 4);
    lv_arc_set_rotation(arc, 135);
    lv_arc_set_bg_angles(arc, 0, 270);
    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_value(arc, 0);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(arc, 12, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, COL_TILE_BORDER, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 12, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, color, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_KNOB);

    g.value = lv_label_create(card);
    lv_obj_set_style_text_font(g.value, font_large, 0);
    lv_obj_set_style_text_color(g.value, COL_TEXT, 0);
    lv_label_set_text(g.value, "--");
    lv_obj_align_to(g.value, arc, LV_ALIGN_CENTER, 0, -8);

    g.unit = lv_label_create(card);
    lv_obj_set_style_text_color(g.unit, COL_TEXT_MUTED, 0);
    lv_label_set_text(g.unit, unit ? unit : "");
    lv_obj_align_to(g.unit, arc, LV_ALIGN_CENTER, 0, 16);

    lv_obj_t *lbl = lv_label_create(card);
    lv_obj_set_style_text_color(lbl, COL_TEXT_MUTED, 0);
    lv_label_set_text(lbl, label ? label : "");
    lv_obj_align(lbl, LV_ALIGN_BOTTOM_MID, 0, 0);

    g.arc = arc;
    return g;
}

static void set_gauge(gauge_t *g, int pct, const char *val, lv_color_t col)
{
    if (!g || !g->arc) return;
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    lv_arc_set_value(g->arc, pct);
    lv_obj_set_style_arc_color(g->arc, col, LV_PART_INDICATOR);
    if (g->value && val) {
        lv_label_set_text(g->value, val);
        lv_obj_align_to(g->value, g->arc, LV_ALIGN_CENTER, 0, -8);
    }
}

static lv_obj_t *create_card(lv_obj_t *parent, int32_t x, int32_t y,
                             int32_t w, int32_t h, const char *clabel)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_add_style(card, &style_tile, 0);
    lv_obj_set_size(card, w, h);
    lv_obj_set_pos(card, x, y);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    if (clabel) {
        lv_obj_t *l = lv_label_create(card);
        lv_obj_add_style(l, &style_tile_title, 0);
        lv_label_set_text(l, clabel);
        lv_obj_align(l, LV_ALIGN_TOP_LEFT, 0, 0);
    }
    return card;
}

/* Overview > PROTOCOL STATUS tiles. The widgets are kept so
 * overview_proto_update() can rewrite them from live protocol state. */
typedef struct { lv_obj_t *nm; lv_obj_t *st; lv_obj_t *dot; } proto_tile_t;
static proto_tile_t ov_ptile[4];

static proto_tile_t create_proto_tile(lv_obj_t *parent, int32_t x, int32_t y,
                              int32_t w, int32_t h, const char *name,
                              const char *status, lv_color_t led)
{
    lv_obj_t *t = lv_obj_create(parent);
    lv_obj_remove_style_all(t);
    lv_obj_set_size(t, w, h);
    lv_obj_set_pos(t, x, y);
    lv_obj_set_style_bg_color(t, COL_BG_SCREEN, 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(t, COL_TILE_BORDER, 0);
    lv_obj_set_style_border_width(t, 1, 0);
    lv_obj_set_style_radius(t, 7, 0);
    lv_obj_set_style_pad_all(t, 7, 0);
    lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *nm = lv_label_create(t);
    lv_obj_set_style_text_color(nm, COL_TEXT, 0);
    lv_label_set_text(nm, name);
    lv_obj_align(nm, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_t *dot = lv_obj_create(t);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 9, 9);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, led, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_align(dot, LV_ALIGN_BOTTOM_LEFT, 0, -2);

    lv_obj_t *st = lv_label_create(t);
    lv_obj_set_style_text_color(st, COL_TEXT_MUTED, 0);
    lv_label_set_text(st, status);
    lv_obj_align(st, LV_ALIGN_BOTTOM_LEFT, 16, 0);
    return (proto_tile_t){ .nm = nm, .st = st, .dot = dot };
}

/* A single interface tile (fieldbus / industrial bus) with detail rows:
 *   [LED] Name                    Type
 *   key           val
 *   ...
 *   Bound: <binding>
 * Values are static placeholders (no serial/CAN telemetry feed yet). */
static void create_iface_tile(lv_obj_t *parent, int32_t x, int32_t y,
                              int32_t w, int32_t h, const char *name,
                              const char *type, lv_color_t led,
                              const char *keys, const char *vals,
                              const char *bound)
{
    lv_obj_t *t = lv_obj_create(parent);
    lv_obj_remove_style_all(t);
    lv_obj_set_size(t, w, h);
    lv_obj_set_pos(t, x, y);
    lv_obj_set_style_bg_color(t, COL_BG_SCREEN, 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(t, COL_TILE_BORDER, 0);
    lv_obj_set_style_border_width(t, 1, 0);
    lv_obj_set_style_radius(t, 7, 0);
    lv_obj_set_style_pad_all(t, 10, 0);
    lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *dot = lv_obj_create(t);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 9, 9);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, led, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_align(dot, LV_ALIGN_TOP_LEFT, 0, 4);

    lv_obj_t *nm = lv_label_create(t);
    lv_obj_set_style_text_color(nm, COL_TEXT, 0);
    lv_label_set_text(nm, name);
    lv_obj_align(nm, LV_ALIGN_TOP_LEFT, 16, 0);

    lv_obj_t *ty = lv_label_create(t);
    lv_obj_set_style_text_color(ty, COL_TEXT_MUTED, 0);
    lv_label_set_text(ty, type);
    lv_obj_align(ty, LV_ALIGN_TOP_RIGHT, 0, 2);

    lv_obj_t *kl = lv_label_create(t);
    lv_obj_set_style_text_color(kl, COL_TEXT_MUTED, 0);
    lv_obj_set_style_text_line_space(kl, 6, 0);
    lv_label_set_text(kl, keys);
    lv_obj_align(kl, LV_ALIGN_TOP_LEFT, 0, 28);

    lv_obj_t *vl = lv_label_create(t);
    lv_obj_set_style_text_color(vl, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(vl, 6, 0);
    lv_obj_set_style_text_align(vl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(vl, vals);
    lv_obj_align(vl, LV_ALIGN_TOP_RIGHT, 0, 28);

    if (bound) {
        lv_obj_t *b = lv_label_create(t);
        lv_obj_set_style_text_color(b, COL_TEXT_MUTED, 0);
        lv_label_set_text(b, bound);
        lv_obj_align(b, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    }
}

static void overview_create(lv_obj_t *parent)
{
    /* Overview scrolls vertically: the visible screen shows the hero + the
     * network/protocol row; the fieldbus section sits below the fold. */
    lv_obj_add_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(parent, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(parent, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_style_bg_color(parent, COL_BG_SCREEN, 0);

    /* ---- Hero row: device identity card + 3 arc gauges ---- */
    lv_obj_t *dev = create_card(parent, 8, 8, 260, 194, NULL);

    lv_obj_t *ic = lv_obj_create(dev);
    lv_obj_remove_style_all(ic);
    lv_obj_set_size(ic, 36, 36);
    lv_obj_set_style_radius(ic, 9, 0);
    lv_obj_set_style_bg_color(ic, COL_ACCENT, 0);
    lv_obj_set_style_bg_opa(ic, LV_OPA_COVER, 0);
    lv_obj_align(ic, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_t *icl = lv_label_create(ic);
    lv_obj_set_style_text_color(icl, lv_color_white(), 0);
    lv_label_set_text(icl, LV_SYMBOL_LIST);
    lv_obj_center(icl);

    lv_obj_t *dt = lv_label_create(dev);
    lv_obj_set_style_text_font(dt, font_large, 0);
    lv_obj_set_style_text_color(dt, COL_TEXT, 0);
    lv_label_set_text(dt, "Device");
    lv_obj_align(dt, LV_ALIGN_TOP_LEFT, 46, -2);

    lv_obj_t *dsub = lv_label_create(dev);
    lv_obj_set_style_text_color(dsub, COL_TEXT_MUTED, 0);
    lv_label_set_text(dsub, "FlexiDon iX");
    lv_obj_align(dsub, LV_ALIGN_TOP_LEFT, 46, 28);

    lv_obj_t *keys = lv_label_create(dev);
    lv_obj_set_style_text_color(keys, COL_TEXT_MUTED, 0);
    lv_obj_set_style_text_line_space(keys, 6, 0);
    lv_label_set_text(keys, "Model\nFirmware\nUI\nSerial\nUptime");
    lv_obj_align(keys, LV_ALIGN_TOP_LEFT, 0, 60);

    ov_dev_vals = lv_label_create(dev);
    lv_obj_set_style_text_color(ov_dev_vals, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(ov_dev_vals, 6, 0);
    lv_obj_set_width(ov_dev_vals, 160);
    lv_obj_set_style_text_align(ov_dev_vals, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(ov_dev_vals,
                      DEV_MODEL "\n" DEV_FW "\n" DEV_UI "\n" DEV_SERIAL "\n--:--:--");
    lv_obj_align(ov_dev_vals, LV_ALIGN_TOP_RIGHT, 0, 60);

    ov_g_load = create_gauge(parent, 276, 8, 138, 194, "CPU LOAD", "LOAD", COL_ACCENT);
    ov_g_temp = create_gauge(parent, 422, 8, 138, 194, "CPU TEMP", "TEMP", COL_LED_GREEN);
    ov_g_mem  = create_gauge(parent, 568, 8, 140, 194, "MEMORY",   "RAM",
                             lv_color_hex(COL_MEM_HEX));

    /* ---- Bottom row: network / uplink + protocol status ---- */
    lv_obj_t *net = create_card(parent, 8, 210, 346, 156, "NETWORK / UPLINK");
    ov_net_led = lv_obj_create(net);
    lv_obj_remove_style_all(ov_net_led);
    lv_obj_set_size(ov_net_led, 10, 10);
    lv_obj_set_style_radius(ov_net_led, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ov_net_led, COL_LED_OFF, 0);
    lv_obj_set_style_bg_opa(ov_net_led, LV_OPA_COVER, 0);
    lv_obj_align(ov_net_led, LV_ALIGN_TOP_RIGHT, 0, 4);

    lv_obj_t *nkeys = lv_label_create(net);
    lv_obj_set_style_text_color(nkeys, COL_TEXT_MUTED, 0);
    lv_obj_set_style_text_line_space(nkeys, 8, 0);
    lv_label_set_text(nkeys, "LAN 1\nIP Address\nGateway\nDNS");
    lv_obj_align(nkeys, LV_ALIGN_TOP_LEFT, 0, 30);

    ov_net_vals = lv_label_create(net);
    lv_obj_set_style_text_color(ov_net_vals, COL_TEXT, 0);
    lv_obj_set_style_text_line_space(ov_net_vals, 8, 0);
    lv_obj_set_width(ov_net_vals, 200);
    lv_obj_set_style_text_align(ov_net_vals, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(ov_net_vals, LV_LABEL_LONG_CLIP);
    lv_label_set_text(ov_net_vals, "--\n--\n--\n--");
    lv_obj_align(ov_net_vals, LV_ALIGN_TOP_RIGHT, 0, 30);

    lv_obj_t *proto = create_card(parent, 362, 210, 346, 156, "PROTOCOL STATUS");
    /* Initial text only; overview_proto_update() fills in the live protocols
     * (Modbus / DLMS, shown once configured) and the remaining placeholders. */
    ov_ptile[0] = create_proto_tile(proto,   0, 22, 159, 54, "--", "", COL_LED_OFF);
    ov_ptile[1] = create_proto_tile(proto, 167, 22, 159, 54, "--", "", COL_LED_OFF);
    ov_ptile[2] = create_proto_tile(proto,   0, 82, 159, 54, "--", "", COL_LED_OFF);
    ov_ptile[3] = create_proto_tile(proto, 167, 82, 159, 54, "--", "", COL_LED_OFF);

    /* ---- Below the fold: fieldbus / industrial bus (scroll down) ----
     * Serial 1 + Serial 2 share the top row; CAN 1 sits below. */
    lv_obj_t *fb = create_card(parent, 8, 374, 700, 364,
                               "FIELDBUS / INDUSTRIAL BUS INTERFACES");
    create_iface_tile(fb,   0, 30, 336, 150, "Serial 1", "RS-232", COL_LED_GREEN,
                      "Baud\nFrame\nFlow", "115200\n8 / None / 1\nNone",
                      "Bound: none");
    create_iface_tile(fb, 344, 30, 336, 150, "Serial 2", "RS-485", COL_LED_GREEN,
                      "Baud\nFrame\nTerm.", "9600\n8 / Even / 1\nOn",
                      "Bound: Modbus RTU");
    create_iface_tile(fb,   0, 194, 336, 150, "CAN 1", "CAN 2.0B", COL_LED_GREEN,
                      "Bitrate\nMode\nBus Load", "250 kbit/s\nNormal\n12%",
                      "Bound: none");
}

/* Fill the PROTOCOL STATUS card: configured live protocols first (Modbus,
 * DLMS), the PLC and MQTT (while switched on) with their real state, then the
 * OPC UA placeholder (no status feed yet), first four wins. A protocol that is not configured is
 * not listed. */
static void overview_proto_update(void)
{
    struct { char name[24]; char st[32]; lv_color_t led; } row[8];
    int n = 0;

    mb_conn_t mc;
    if (mv_get_conn(&mc) == 0) {
        int cfg = mv_read_count() > 0 || (mc.xport == MB_XPORT_RTU ? mc.serial_port[0] != '\0'
                                                                    : mc.ip_address[0] != '\0');
        if (cfg) {
            snprintf(row[n].name, sizeof(row[n].name), "%s",
                     mc.xport == MB_XPORT_RTU ? "Modbus RTU" : "Modbus TCP");
            if (mc.connected && mc.enabled) { snprintf(row[n].st, sizeof(row[n].st), "Connected");  row[n].led = COL_LED_GREEN; }
            else if (mc.enabled && !mv_poller_running()) { snprintf(row[n].st, sizeof(row[n].st), "Poller stopped"); row[n].led = COL_LED_RED; }
            else if (mc.enabled)                 { snprintf(row[n].st, sizeof(row[n].st), "Connecting"); row[n].led = COL_LED_YELLOW; }
            else                                 { snprintf(row[n].st, sizeof(row[n].st), "Disabled");   row[n].led = COL_LED_OFF; }
            n++;
        }
    }

    dlc_conn_t dc;
    if (dv_get_conn(&dc) == 0 && (dv_read_count() > 0 || dc.ip_address[0] != '\0')) {
        snprintf(row[n].name, sizeof(row[n].name), "DLMS / COSEM");
        if (dv_is_connected() && dc.enabled) {
            int nr = dv_read_count();
            snprintf(row[n].st, sizeof(row[n].st), "Connected %d", nr);
            row[n].led = COL_LED_GREEN;
        } else if (dc.enabled && !dv_poller_running()) { snprintf(row[n].st, sizeof(row[n].st), "Poller stopped"); row[n].led = COL_LED_RED; }
        else if (dc.enabled)   { snprintf(row[n].st, sizeof(row[n].st), "Connecting"); row[n].led = COL_LED_YELLOW; }
        else                   { snprintf(row[n].st, sizeof(row[n].st), "Disabled");   row[n].led = COL_LED_OFF; }
        n++;
    }

    plc_view_t pv;
    pv_get(&pv);
    snprintf(row[n].name, sizeof(row[n].name), "PLC");
    if (!pv.alive)            { snprintf(row[n].st, sizeof(row[n].st), "Not running"); row[n].led = COL_LED_RED; }
    else if (pv.state == 1)   { snprintf(row[n].st, sizeof(row[n].st), "Run  %u ms", pv.cycle_ms); row[n].led = COL_LED_GREEN; }
    else if (pv.state == 2)   { snprintf(row[n].st, sizeof(row[n].st), "Fault");   row[n].led = COL_LED_RED; }
    else                      { snprintf(row[n].st, sizeof(row[n].st), "Stopped"); row[n].led = COL_LED_OFF; }
    n++;

    /* JSON and Sparkplug B, one row: the worse of those switched on (design 04 §9) */
    {
        mqtt_view_t mv[2];
        char st[2][48];
        int s[2];
        for (int k = 0; k < 2; k++) {
            mqv_get(k == 0 ? MQV_JSON : MQV_SPARKPLUG, &mv[k]);
            s[k] = mv[k].enabled ? link_state(&mv[k], st[k], sizeof(st[k])) : -1;
        }
        int w = s[0] >= s[1] ? 0 : 1;
        if (s[w] >= 0) {
            snprintf(row[n].name, sizeof(row[n].name), "MQTT");
            if (s[0] >= 0 && s[1] >= 0 && s[w] > 0)      /* both on: say which one */
                snprintf(row[n].st, sizeof(row[n].st), "%s %.24s", w == 0 ? "JSON" : "SpB", st[w]);
            else
                snprintf(row[n].st, sizeof(row[n].st), "%.31s", st[w]);
            row[n].led = led_of(s[w]);
            n++;
        }
    }

    /* Placeholder (no status feed yet). */
    snprintf(row[n].name, sizeof(row[n].name), "OPC UA");      snprintf(row[n].st, sizeof(row[n].st), "Idle");      row[n++].led = COL_LED_YELLOW;

    for (int i = 0; i < 4; i++) {
        if (!ov_ptile[i].nm) continue;
        if (i < n) {
            lv_label_set_text(ov_ptile[i].nm, row[i].name);
            lv_label_set_text(ov_ptile[i].st, row[i].st);
            lv_obj_set_style_bg_color(ov_ptile[i].dot, row[i].led, 0);
        } else {
            lv_label_set_text(ov_ptile[i].nm, "");
            lv_label_set_text(ov_ptile[i].st, "");
            lv_obj_set_style_bg_opa(ov_ptile[i].dot, LV_OPA_TRANSP, 0);
        }
    }
}

static void overview_update(void)
{
    char buf[64];

    /* ---- CPU temperature gauge ---- */
    float t = 0.0f;
    int   have_temp = (read_cpu_temperature_c(&t) == 0);
    if (have_temp) {
        int pct = (int)((t / 85.0f) * 100.0f);
        lv_color_t c = (t >= 75.0f) ? COL_LED_RED
                     : (t >= 60.0f) ? COL_LED_YELLOW
                                    : COL_LED_GREEN;
        snprintf(buf, sizeof(buf), "%d\xC2\xB0", (int)(t + 0.5f));
        set_gauge(&ov_g_temp, pct, buf, c);
    } else {
        set_gauge(&ov_g_temp, 0, "N/A", COL_LED_OFF);
    }

    /* ---- CPU load + memory gauges, device-card uptime ---- */
    struct sysinfo si;
    if (sysinfo(&si) == 0) {
        int load_pct = read_cpu_load_pct();
        if (load_pct >= 0) {
            snprintf(buf, sizeof(buf), "%d%%", load_pct);
            set_gauge(&ov_g_load, load_pct, buf, COL_ACCENT);
        }

        int mem_pct = read_mem_used_pct();
        if (mem_pct >= 0) {
            snprintf(buf, sizeof(buf), "%d%%", mem_pct);
            set_gauge(&ov_g_mem, mem_pct, buf, lv_color_hex(COL_MEM_HEX));
        }

        unsigned long up = si.uptime;
        snprintf(buf, sizeof(buf), "%02lu:%02lu:%02lu",
                 up / 3600, (up % 3600) / 60, up % 60);
        if (ov_dev_vals) {
            char v[160];
            snprintf(v, sizeof(v), "%s\n%s\n%s\n%s\n%s",
                     DEV_MODEL, DEV_FW, DEV_UI, DEV_SERIAL, buf);
            lv_label_set_text(ov_dev_vals, v);
        }
    }

    /* ---- Network / uplink — 4-row key/value list + status LED ----
     *     LAN 1        Up / Down
     *     IP Address   x.x.x.x
     *     Gateway      x.x.x.x
     *     DNS          x.x.x.x
     * LED: green = carrier up + has IP; yellow = carrier up but no IP;
     *      red = no carrier / link down. */
    {
        char ip[64]    = {0};
        char iface[32] = "eth0";   /* sensible default if no global IP yet */
        int has_ip = (read_primary_ipv4(ip, sizeof(ip), iface, sizeof(iface)) == 0) && ip[0];

        char state[16] = "?";
        read_link_state(iface, state, sizeof(state));
        int carrier = read_link_carrier(iface);   /* -1 unknown, 0 no, 1 yes */

        char gw[32]  = {0};
        char dns[64] = {0};
        read_default_gateway(gw,  sizeof(gw));
        read_dns_server     (dns, sizeof(dns));

        const char *eth_disp;
        if      (carrier == 1) eth_disp = "Up";
        else if (carrier == 0) eth_disp = "Down";
        else                   eth_disp = state;       /* fallback */

        if (ov_net_vals) {
            char vbuf[256];
            snprintf(vbuf, sizeof(vbuf), "%s\n%s\n%s\n%s",
                     eth_disp,
                     has_ip  ? ip  : "--",
                     gw[0]   ? gw  : "--",
                     dns[0]  ? dns : "--");
            lv_label_set_text(ov_net_vals, vbuf);
        }

        if (ov_net_led) {
            lv_color_t c = (has_ip && carrier != 0) ? COL_LED_GREEN
                         : (carrier == 0)           ? COL_LED_RED
                                                    : COL_LED_YELLOW;
            lv_obj_set_style_bg_color(ov_net_led, c, 0);
        }
    }

    overview_proto_update();
}

/*****************************
 *            PLC
 *****************************/
static lv_obj_t *plc_page_button(lv_obj_t *parent, const char *txt, lv_color_t col)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 108, 56);
    lv_obj_set_style_bg_color(b, col, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_add_event_cb(b, plc_mode_open_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = ui_label(b, txt, font_normal, lv_color_white());
    lv_obj_center(l);
    return b;
}

static void plc_create(lv_obj_t *parent)
{
    /* State with Run, Stop, Reset: each opens the PLC mode dialog, which does it */
    card_t c = card_create(parent, PAD, PAD, PAGE_W - 2 * PAD, 88, NULL);
    lv_obj_set_layout(c.root, LV_LAYOUT_NONE);
    pl_dot = dot_create(c.root, 14);
    lv_obj_align(pl_dot, LV_ALIGN_TOP_LEFT, 0, 9);
    pl_state = ui_label(c.root, "--", font_large, COL_TEXT);
    lv_obj_align(pl_state, LV_ALIGN_TOP_LEFT, 24, 0);
    pl_sub = ui_label(c.root, "", font_small, COL_TEXT_MUTED);
    lv_label_set_long_mode(pl_sub, LV_LABEL_LONG_DOT);
    lv_obj_set_width(pl_sub, 330);
    lv_obj_align(pl_sub, LV_ALIGN_BOTTOM_LEFT, 0, -2);
    lv_obj_t *bt = ui_box(c.root);
    lv_obj_set_size(bt, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    flex(bt, LV_FLEX_FLOW_ROW, LV_FLEX_ALIGN_START, 8);
    lv_obj_align(bt, LV_ALIGN_RIGHT_MID, 0, 0);
    pl_run   = plc_page_button(bt, LV_SYMBOL_PLAY " Run", lv_color_hex(0x2e8b3d));
    pl_stop  = plc_page_button(bt, LV_SYMBOL_STOP " Stop", lv_color_hex(0xb5402f));
    pl_reset = plc_page_button(bt, LV_SYMBOL_REFRESH " Reset", lv_color_hex(0x8a6d1f));

    /* Inputs, outputs, timing */
    const int32_t y = PAD + 88 + GAP, h = PAGE_H - y - PAD, w = (PAGE_W - 2 * PAD - 2 * GAP) / 3;
    char n[16];
    card_t in = card_create(parent, PAD, y, w, h, "Inputs");
    card_t out = card_create(parent, PAD + w + GAP, y, w, h, "Outputs");
    for (int i = 0; i < PV_IO; i++) {
        snprintf(n, sizeof(n), "io.di%d", i + 1);
        pl_di[i] = row_create(in.root, n, true);
        snprintf(n, sizeof(n), "io.do%d", i + 1);
        pl_do[i] = row_create(out.root, n, true);
    }
    row_flat(&pl_di[PV_IO - 1]);
    row_flat(&pl_do[PV_IO - 1]);

    card_t tm = card_create(parent, PAD + 2 * (w + GAP), y, PAGE_W - 2 * PAD - 2 * (w + GAP), h, "Timing");
    pl_cycle    = row_create(tm.root, "Cycle time", false);
    pl_scan     = row_create(tm.root, "Scan time", false);
    pl_scan_max = row_create(tm.root, "Longest scan", false);
    pl_late     = row_create(tm.root, "Latest start", false);
    pl_missed   = row_create(tm.root, "Missed cycles", false);
    pl_math     = row_create(tm.root, "Calc. errors", false);
    row_flat(&pl_math);
    plc_update();
}

static void set_enabled(lv_obj_t *btn, bool on);
static void plc_mode_update(const plc_view_t *p);

static void plc_update(void)
{
    plc_view_t p;
    char buf[96];
    pv_get(&p);
    const char *t;
    int s = plc_state_of(&p, &t);

    ui_text(pl_state, t);
    set_bg(pl_dot, level_col(s));
    if (!p.alive)             snprintf(buf, sizeof(buf), "No data from the PLC");
    else if (p.programs == 1) snprintf(buf, sizeof(buf), "%.24s, version %u, cycle %u ms", p.program, p.version, p.cycle_ms);
    else if (p.programs)      snprintf(buf, sizeof(buf), "%d programs, version %u, cycle %u ms", p.programs, p.version, p.cycle_ms);
    else                      snprintf(buf, sizeof(buf), "No program: apply one on the web page");
    ui_text(pl_sub, buf);
    set_enabled(pl_run,   p.alive && p.state == 0 && p.programs > 0);
    set_enabled(pl_stop,  p.alive && p.state == 1);
    set_enabled(pl_reset, p.alive && p.state == 2);
    plc_mode_update(&p);

    for (int i = 0; i < PV_IO; i++) {
        bool di = p.di & (1u << i), dout = p.dout & (1u << i);
        row_set(&pl_di[i], !p.io_ok ? "--" : di ? "ON" : "OFF");
        row_dot(&pl_di[i], p.io_ok && di ? COL_LED_GREEN : COL_LED_OFF);
        row_set(&pl_do[i], !p.io_ok ? "--" : dout ? "ON" : "OFF");
        row_dot(&pl_do[i], p.io_ok && dout ? COL_LED_GREEN : COL_LED_OFF);
    }

    if (!p.alive) {
        row_t *r[6] = { &pl_cycle, &pl_scan, &pl_scan_max, &pl_late, &pl_missed, &pl_math };
        for (int i = 0; i < 6; i++) row_set(r[i], "--");
        return;
    }
    if (p.programs) snprintf(buf, sizeof(buf), "%u ms", p.cycle_ms);
    else            snprintf(buf, sizeof(buf), "--");
    row_set(&pl_cycle, buf);
    snprintf(buf, sizeof(buf), "%.2f ms", p.scan_us / 1000.0);
    row_set(&pl_scan, buf);
    snprintf(buf, sizeof(buf), "%.2f ms", p.scan_max_us / 1000.0);
    row_set(&pl_scan_max, buf);
    snprintf(buf, sizeof(buf), "%.2f ms", p.late_max_us / 1000.0);
    row_set(&pl_late, buf);
    snprintf(buf, sizeof(buf), "%lu", (unsigned long)p.missed);
    row_set(&pl_missed, buf);
    set_text_col(pl_missed.val, p.missed ? COL_LED_YELLOW : COL_TEXT);
    snprintf(buf, sizeof(buf), "%lu", (unsigned long)p.math_errors);
    row_set(&pl_math, buf);
    set_text_col(pl_math.val, p.math_errors ? COL_LED_YELLOW : COL_TEXT);
}

/*****************************
 *         SCREENS
 *****************************/
/* The user's own pages, designed on the web page (screens_view.c, design 05). */
static void screens_create(lv_obj_t *parent)
{
    sv_theme_t t = {
        .bg = COL_BG_SCREEN, .card = COL_TILE_BG, .border = COL_TILE_BORDER, .pressed = COL_TILE_PRESSED,
        .accent = COL_ACCENT, .text = COL_TEXT, .muted = COL_TEXT_MUTED, .green = COL_LED_GREEN,
        .yellow = COL_LED_YELLOW, .red = COL_LED_RED, .off = COL_LED_OFF,
        .font = { font_small, font_normal, font_large,
#if LV_FONT_MONTSERRAT_32
                  &lv_font_montserrat_32,
#else
                  NULL,
#endif
#if LV_FONT_MONTSERRAT_48
                  &lv_font_montserrat_48,
#else
                  NULL,
#endif
        },
    };
    sv_create(parent, &t);
}

/*****************************
 *        PROTOCOLS
 *****************************/
static void proto_show(void)
{
    for (uint32_t k = 0; k < 2; k++) show(pp[k].panel, k == proto_sel);
}

static void proto_dd_cb(lv_event_t *e)
{
    proto_sel = lv_dropdown_get_selected(lv_event_get_target(e));
    if (proto_sel > 1) proto_sel = 0;
    lv_dropdown_set_text(pr_dd, proto_name[proto_sel]);
    proto_show();
    protocols_update();
}

static void proto_page_create(lv_obj_t *parent, proto_page_t *pg, const char *const info[4])
{
    pg->panel = ui_box(parent);
    lv_obj_set_size(pg->panel, PAGE_W, PAGE_H - 62);
    lv_obj_set_pos(pg->panel, 0, 62);

    /* State: Connected, Modbus TCP master ............ set up on the web page */
    card_t c = card_create(pg->panel, PAD, 0, PAGE_W - 2 * PAD, 52, NULL);
    lv_obj_set_layout(c.root, LV_LAYOUT_NONE);
    pg->status = ui_label(c.root, "--", font_large, COL_TEXT);
    lv_obj_align(pg->status, LV_ALIGN_LEFT_MID, 0, 0);
    pg->kind = ui_label(c.root, "", font_small, COL_TEXT_MUTED);
    lv_obj_align_to(pg->kind, pg->status, LV_ALIGN_OUT_RIGHT_MID, 12, 2);
    lv_obj_t *hint = ui_label(c.root, "Set up on the web page", font_small, COL_TEXT_MUTED);
    lv_obj_align(hint, LV_ALIGN_RIGHT_MID, 0, 0);

    /* Connection details, then every value with its quality; scrolls */
    c = card_create(pg->panel, PAD, 52 + GAP, PAGE_W - 2 * PAD, PAGE_H - 62 - 52 - GAP - PAD, NULL);
    lv_obj_add_flag(c.root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(c.root, LV_DIR_VER);
    for (int i = 0; i < 4; i++) pg->info[i] = row_create(c.root, info[i], i == 0);
    lv_obj_t *v = ui_label(c.root, "Values", font_small, COL_TEXT_MUTED);
    lv_obj_set_style_pad_top(v, 10, 0);
    lv_obj_set_style_pad_bottom(v, 2, 0);
    pg->none = ui_label(c.root, "No values set up", font_normal, COL_TEXT_MUTED);
    lv_obj_set_style_pad_ver(pg->none, 6, 0);
    for (int i = 0; i < PROTO_ROWS; i++) {
        pg->tag[i] = row_create(c.root, "", false);
        show(pg->tag[i].root, false);
    }
}

static void protocols_create(lv_obj_t *parent)
{
    pr_dd = lv_dropdown_create(parent);
    lv_dropdown_set_options(pr_dd, "Modbus\nDLMS");
    lv_dropdown_set_selected(pr_dd, proto_sel);
    lv_dropdown_set_text(pr_dd, proto_name[proto_sel]);
    lv_obj_set_size(pr_dd, 260, 44);
    lv_obj_set_pos(pr_dd, PAD, PAD);
    lv_obj_set_style_text_font(pr_dd, font_large, 0);
    lv_obj_set_style_bg_color(pr_dd, COL_TILE_BG, 0);
    lv_obj_set_style_text_color(pr_dd, COL_TEXT, 0);
    lv_obj_set_style_border_color(pr_dd, COL_ACCENT, 0);
    lv_obj_set_style_border_width(pr_dd, 1, 0);
    lv_obj_set_style_pad_ver(pr_dd, 8, 0);
    lv_obj_t *list = lv_dropdown_get_list(pr_dd);
    lv_obj_set_style_text_font(list, font_normal, 0);
    lv_obj_set_style_bg_color(list, COL_TILE_BG, 0);
    lv_obj_set_style_text_color(list, COL_TEXT, 0);
    lv_obj_set_style_border_color(list, COL_ACCENT, 0);
    lv_obj_set_style_text_line_space(list, 22, 0);
    lv_obj_set_style_bg_color(list, COL_ACCENT, LV_PART_SELECTED | LV_STATE_CHECKED);
    lv_obj_add_event_cb(pr_dd, proto_dd_cb, LV_EVENT_VALUE_CHANGED, NULL);

    pr_chip = chip_create(parent);
    lv_obj_align(pr_chip, LV_ALIGN_TOP_RIGHT, -PAD, PAD + 12);

    static const char *const mb[4] = { "Connection", "Values read", "Successful reads", "Read errors" };
    static const char *const dl[4] = { "Meter", "Meter ID", "Last read", "Errors" };
    proto_page_create(parent, &pp[0], mb);
    proto_page_create(parent, &pp[1], dl);
    proto_show();
}

/* The values of one protocol; returns how many are good, *n how many there are. */
static int proto_values(proto_page_t *pg, int which, int *n)
{
    int good = 0, k = 0;
    int cnt = which == 0 ? mv_read_count() : dv_read_count();
    for (int i = 0; i < cnt && k < PROTO_ROWS; i++) {
        mdcu_tag_ref_t ref;
        const char *name;
        bool has;
        if (which == 0) {
            mb_read_t e;
            if (mv_get_read(i, &e) != 0 || !e.enabled) continue;
            has = mv_get_tag(i, &ref) == 0;
            name = e.name[0] ? e.name : "value";
            row_tag(&pg->tag[k], has ? &ref : NULL, name);
        } else {
            dlc_read_t e;
            if (dv_get_read(i, &e) != 0 || !e.enabled) continue;
            has = dv_get_tag(i, &ref) == 0;
            name = e.name[0] ? e.name : e.obis;
            row_tag(&pg->tag[k], has ? &ref : NULL, name);
        }
        mdcu_tag_val_t v;
        if (has && mdcu_tag_read(&ref, 0, &v) == 0 && v.quality == MDCU_Q_GOOD) good++;
        show(pg->tag[k].root, true);
        k++;
    }
    for (int i = k; i < PROTO_ROWS; i++) show(pg->tag[i].root, false);
    show(pg->none, k == 0);
    *n = k;
    return good;
}

static void protocols_update(void)
{
    char buf[128], st[2][48];
    const char *kind;
    int s[2];
    s[0] = modbus_state(st[0], sizeof(st[0]), &kind);
    s[1] = dlms_state(st[1], sizeof(st[1]));

    /* the list shows every protocol's state; the closed drop-down just its name */
    if (!lv_dropdown_is_open(pr_dd)) {
        snprintf(buf, sizeof(buf), "Modbus - %s\nDLMS - %s", st[0], st[1]);
        if (strcmp(lv_dropdown_get_options(pr_dd), buf) != 0) {
            lv_dropdown_set_options(pr_dd, buf);
            lv_dropdown_set_selected(pr_dd, proto_sel);
        }
    }

    proto_page_t *pg = &pp[proto_sel];
    ui_text(pg->status, st[proto_sel]);
    set_text_col(pg->status, s[proto_sel] == 3 ? COL_TEXT_MUTED : level_col(s[proto_sel]));
    ui_text(pg->kind, proto_sel == 0 ? kind : "DLMS/COSEM client");
    lv_obj_align_to(pg->kind, pg->status, LV_ALIGN_OUT_RIGHT_MID, 12, 2);

    if (proto_sel == 0) {
        mb_conn_t c;
        modbus_data_t d;
        if (mv_get_conn(&c) == 0) {
            if (c.xport == MB_XPORT_RTU)  snprintf(buf, sizeof(buf), "%.40s", c.serial_port);
            else if (c.ip_address[0])     snprintf(buf, sizeof(buf), "%s:%u", c.ip_address, c.port);
            else                          snprintf(buf, sizeof(buf), "--");
            row_set(&pg->info[0], buf);
            int nr = mv_read_count();
            snprintf(buf, sizeof(buf), "%d, every %u ms", nr, (unsigned)c.poll_ms);
            row_set(&pg->info[1], buf);
        }
        row_dot(&pg->info[0], level_col(s[0]));
        if (mv_get_data(&d) == 0) {
            snprintf(buf, sizeof(buf), "%lu", (unsigned long)d.success_count);
            row_set(&pg->info[2], buf);
            snprintf(buf, sizeof(buf), "%lu", (unsigned long)d.error_count);
            row_set(&pg->info[3], buf);
            set_text_col(pg->info[3].val, d.error_count ? COL_LED_YELLOW : COL_TEXT);
        }
    } else {
        dlc_conn_t c;
        dlc_data_t d;
        dv_refresh();
        if (dv_get_conn(&c) == 0) {
            if (c.ip_address[0]) snprintf(buf, sizeof(buf), "%s:%u", c.ip_address, c.port);
            else                 snprintf(buf, sizeof(buf), "--");
            row_set(&pg->info[0], buf);
        }
        row_dot(&pg->info[0], level_col(s[1]));
        if (dv_get_data(&d) == 0) {
            snprintf(buf, sizeof(buf), "%.40s", d.meter_id[0] ? d.meter_id : "--");
            row_set(&pg->info[1], buf);
            time_t t = (time_t)d.last_update_time;
            struct tm tmv;
            if (d.last_update_time && localtime_r(&t, &tmv)) strftime(buf, sizeof(buf), "%H:%M:%S", &tmv);
            else snprintf(buf, sizeof(buf), "--");
            row_set(&pg->info[2], buf);
            snprintf(buf, sizeof(buf), "%lu", (unsigned long)d.error_count);
            row_set(&pg->info[3], buf);
            set_text_col(pg->info[3].val, d.error_count ? COL_LED_YELLOW : COL_TEXT);
        }
    }

    int n, good = proto_values(pg, (int)proto_sel, &n);
    if (n == 0 || s[proto_sel] == 3) chip_set(pr_chip, "", COL_LED_OFF);
    else {
        snprintf(buf, sizeof(buf), "%d of %d values good", good, n);
        chip_set(pr_chip, buf, good == n ? COL_LED_GREEN : good ? COL_LED_YELLOW : COL_LED_RED);
    }
}

/*****************************
 *            IOT
 *****************************/
static void iot_create(lv_obj_t *parent)
{
    const int32_t w = (PAGE_W - 2 * PAD - GAP) / 2;
    const char *title[2] = { "MQTT JSON", "Sparkplug B" };
    for (int k = 0; k < 2; k++) {
        iot_card_t *c = &iot[k];
        c->c = card_create(parent, PAD + k * (w + GAP), PAD, w, PAGE_H - 2 * PAD, title[k]);
        c->status = ui_label(c->c.root, "--", font_large, COL_TEXT);
        c->sub = ui_label(c->c.root, "", font_small, COL_TEXT_MUTED);
        lv_obj_set_style_pad_bottom(c->sub, 6, 0);
        c->broker  = row_create(c->c.root, "Broker", false);
        c->topic   = row_create(c->c.root, "Topic", false);
        c->sent    = row_create(c->c.root, "Sent", false);
        c->waiting = row_create(c->c.root, "Waiting", false);
        c->dropped = row_create(c->c.root, "Dropped", false);
        c->last    = row_create(c->c.root, "Last sent", false);
        row_flat(&c->last);
    }
    iot_update();
}

static void iot_update(void)
{
    for (int k = 0; k < 2; k++) {
        iot_card_t *c = &iot[k];
        mqtt_view_t v;
        char st[48], buf[64], t[32];
        mqv_get(k == 0 ? MQV_JSON : MQV_SPARKPLUG, &v);
        int s = mqtt_state(&v, st, sizeof(st));
        chip_set(c->c.chip, s == 0 ? "Online" : s == 1 ? "Connecting" : s == 2 ? "Fault" : "Off", level_col(s));
        ui_text(c->status, st);
        set_text_col(c->status, s == 3 ? COL_TEXT_MUTED : level_col(s));

        if (!v.enabled)         snprintf(buf, sizeof(buf), "%s", v.configured ? "Switched off on the web page" : "Set up on the web page");
        else if (!v.running)    snprintf(buf, sizeof(buf), "Publisher stopped");
        else if (v.clock_unset) snprintf(buf, sizeof(buf), "Clock not set");
        else if (k == 0)        snprintf(buf, sizeof(buf), "%u rule%s", v.items, v.items == 1 ? "" : "s");
        else                    snprintf(buf, sizeof(buf), "%u metrics, %u device%s", v.items, v.devices, v.devices == 1 ? "" : "s");
        ui_text(c->sub, buf);

        bool on = v.enabled && v.running;
        snprintf(buf, sizeof(buf), "%.26s", v.enabled && v.broker[0] ? v.broker : "--");
        row_set(&c->broker, buf);
        snprintf(buf, sizeof(buf), "%.26s", v.enabled && v.topic[0] ? v.topic : "--");
        row_set(&c->topic, buf);
        snprintf(buf, sizeof(buf), "%lu", (unsigned long)v.sent);
        row_set(&c->sent, on ? buf : "--");
        snprintf(buf, sizeof(buf), "%u", v.buffered);
        row_set(&c->waiting, on ? buf : "--");
        set_text_col(c->waiting.val, on && v.buffered > 100 ? COL_LED_YELLOW : COL_TEXT);
        snprintf(buf, sizeof(buf), "%lu", (unsigned long)v.dropped);
        row_set(&c->dropped, on ? buf : "--");
        set_text_col(c->dropped.val, on && v.dropped ? COL_LED_RED : COL_TEXT);
        row_set(&c->last, on ? ago(v.last_ok_sec, t, sizeof(t)) : "--");
    }
}

/*****************************
 *         SETTINGS
 *****************************/
/* A row of the Settings list; cb: it can be tapped; arrow: with a > on the right
 * (rows that open something). */
static row_t setting_row(lv_obj_t *card, const char *key, const char *val, lv_event_cb_t cb, bool arrow)
{
    row_t r = row_create(card, key, false);
    lv_obj_set_style_pad_ver(r.root, 13, 0);
    set_text_col(r.key, COL_TEXT);
    row_set(&r, val);
    set_text_col(r.val, COL_TEXT_MUTED);
    if (cb) {
        lv_obj_add_flag(r.root, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(r.root, COL_TILE_PRESSED, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(r.root, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_add_event_cb(r.root, cb, LV_EVENT_CLICKED, NULL);
    }
    if (arrow) ui_label(lv_obj_get_parent(r.val), LV_SYMBOL_RIGHT, font_normal, COL_ACCENT);
    return r;
}

/* ---- Restart: asks first, Yes restarts through /sbin/reboot (the shutdown scripts
 * stop the PLC, the drivers and this HMI in order) ---- */
static lv_obj_t *rb_root, *rb_yes, *rb_no, *rb_msg;

static void reboot_close_cb(lv_event_t *e)
{
    (void)e;
    if (!rb_root) return;
    lv_obj_delete_async(rb_root);
    rb_root = rb_yes = rb_no = rb_msg = NULL;
}

static void reboot_yes_cb(lv_event_t *e)
{
    (void)e;
    if (!rb_root) return;
    lv_obj_add_state(rb_yes, LV_STATE_DISABLED);
    lv_obj_add_state(rb_no, LV_STATE_DISABLED);
    fprintf(stderr, "[HMI] restart asked on the display\n");
    sync();
    pid_t pid = fork();
    if (pid == 0) {
        execl("/sbin/reboot", "reboot", (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        ui_text(rb_msg, "Could not restart. Try again.");
        set_text_col(rb_msg, COL_LED_RED);
        lv_obj_remove_state(rb_yes, LV_STATE_DISABLED);
        lv_obj_remove_state(rb_no, LV_STATE_DISABLED);
        return;
    }
    ui_text(rb_msg, "Restarting...");
}

static lv_obj_t *reboot_button(lv_obj_t *parent, const char *txt, lv_color_t col, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 190, 56);
    lv_obj_set_style_bg_color(b, col, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = ui_label(b, txt, font_normal, lv_color_white());
    lv_obj_center(l);
    return b;
}

static void reboot_ask_cb(lv_event_t *e)
{
    (void)e;
    if (rb_root) return;

    /* dimmed screen: nothing else can be touched meanwhile */
    rb_root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(rb_root);
    lv_obj_set_size(rb_root, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_color(rb_root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(rb_root, LV_OPA_60, 0);
    lv_obj_add_flag(rb_root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(rb_root, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *box = lv_obj_create(rb_root);
    lv_obj_remove_style_all(box);
    lv_obj_add_style(box, &style_card, 0);
    lv_obj_set_style_pad_all(box, 20, 0);
    lv_obj_set_size(box, 460, 250);
    lv_obj_center(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = ui_label(box, "Restart the device?", font_large, COL_TEXT);
    lv_obj_set_pos(t, 0, 0);
    t = ui_label(box, "The PLC and all connections stop until the device has started again.",
                 font_normal, COL_TEXT_MUTED);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(t, 418);
    lv_obj_set_pos(t, 0, 42);
    rb_msg = ui_label(box, "", font_normal, COL_TEXT_MUTED);
    lv_obj_set_pos(rb_msg, 0, 100);

    rb_no  = reboot_button(box, "No", COL_TILE_BORDER, reboot_close_cb);
    lv_obj_set_style_text_color(lv_obj_get_child(rb_no, 0), COL_TEXT, 0);
    lv_obj_align(rb_no, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    rb_yes = reboot_button(box, "Yes, restart", lv_color_hex(0xb5402f), reboot_yes_cb);
    lv_obj_align(rb_yes, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
}

static void settings_create(lv_obj_t *parent)
{
    card_t c = card_create(parent, PAD, PAD, PAGE_W - 2 * PAD, LV_SIZE_CONTENT, NULL);
    st_network = setting_row(c.root, "Network", "", network_open_cb, true);
    settings_update();
    setting_row(c.root, "Time", "NTP", NULL, false);

    /* Theme: tap the row to switch; the chosen one is lit */
    st_theme = setting_row(c.root, "Theme", "", theme_toggle_event_cb, false);
    show(st_theme.val, false);
    lv_obj_t *v = lv_obj_get_parent(st_theme.val);
    st_dark  = chip_create(v);
    st_light = chip_create(v);
    lv_obj_move_to_index(st_dark, 0);
    lv_obj_move_to_index(st_light, 1);
    chip_set(st_dark,  "Dark",  theme_dark ? COL_ACCENT : COL_LED_OFF);
    chip_set(st_light, "Light", theme_dark ? COL_LED_OFF : COL_ACCENT);

    static fxa_info_t about;                /* the version, as on About */
    fxa_read(fxa_root(), &about);
    char s[64];
    snprintf(s, sizeof(s), "%s, no updates yet", about.version[0] ? about.version : "unknown");
    setting_row(c.root, "Update", s, NULL, false);
    row_t r = setting_row(c.root, "Restart device", "", reboot_ask_cb, true);
    set_text_col(r.key, COL_LED_RED);
    row_flat(&r);
}

/* Network: Ethernet's address, and what Wi-Fi does. */
static void settings_update(void)
{
    char v[32], sub[64], buf[100];
    if (!st_network.root) return;
    nv_summary(v, sizeof(v), sub, sizeof(sub));
    snprintf(buf, sizeof(buf), "%s (%.40s)", v, sub);
    row_set(&st_network, buf);
}

static void network_open_cb(lv_event_t *e)
{
    (void)e;
    nv_theme_t th = { COL_BG_SCREEN, COL_TILE_BG, COL_TILE_BORDER, COL_TILE_PRESSED, COL_ACCENT, COL_TEXT,
                      COL_TEXT_MUTED, COL_LED_GREEN, COL_LED_YELLOW, COL_LED_RED, font_normal, font_large };
    nv_open(&th, NV_LIST);
}

static void theme_rebuild_async_cb(void *arg)
{
    (void)arg;
    ui_rebuild();
}

static void theme_toggle_event_cb(lv_event_t *e)
{
    (void)e;
    bool new_dark = !theme_dark;
    fprintf(stderr, "[THEME] toggle -> %s\n", new_dark ? "dark" : "light");
    theme_apply(new_dark);
    theme_save(new_dark);
    /* Defer the rebuild so we don't delete the object that's still
     * inside the current event dispatch. */
    lv_async_call(theme_rebuild_async_cb, NULL);
}

/*****************************
 *           ABOUT
 *****************************/
/* The product as the customer sees it: the same data as the web About page
 * (GET /api/system/about), both read through flexidon_about. Builds, parts and
 * kernel are for service: the web's Status > Diagnostics. */
static void about_create(lv_obj_t *parent)
{
    static fxa_info_t a;                    /* 2 kB: not on the stack */
    fxa_read(fxa_root(), &a);
    char s[96];

    card_t c = card_create(parent, PAD, PAD, PAGE_W - 2 * PAD, LV_SIZE_CONTENT, NULL);
    row_t r = row_create(c.root, "Product", false);
    row_set(&r, a.model_name[0] ? a.model_name : "FlexiDon iX");
    snprintf(s, sizeof(s), "%s%s%s%s", a.model, a.model[0] && a.hw_rev[0] ? ", " : "", a.hw_rev[0] ? "rev " : "", a.hw_rev);
    r = row_create(c.root, "Model", false);
    row_set(&r, s[0] ? s : "--");
    snprintf(s, sizeof(s), "%s%s%s", a.version[0] ? a.version : "unknown",
             a.release_date[0] ? ", released " : "", a.release_date);
    r = row_create(c.root, "Version", false);
    row_set(&r, s);
    r = row_create(c.root, "Serial number", false);
    row_set(&r, a.serial[0] ? a.serial : "unknown");
    ab_ip = row_create(c.root, "IP address", false);
    row_set(&ab_ip, a.ip[0] ? a.ip : "not connected");
    r = row_create(c.root, "MAC address", false);
    row_set(&r, a.mac[0] ? a.mac : "--");
    r = row_create(c.root, "Support", false);
    row_set(&r, a.support_web[0] ? a.support_web : "--");
    r = row_create(c.root, "Support email", false);
    row_set(&r, a.support_email[0] ? a.support_email : "--");
    r = row_create(c.root, "Licenses", false);
    row_set(&r, "Open source, see About on the web page");
    row_flat(&r);
}

/* The address can come or change after start (DHCP). */
static void about_update(void)
{
    char ip[16];
    fxa_read_ip(fxa_root(), ip);
    row_set(&ab_ip, ip[0] ? ip : "not connected");
}

/*****************************
 *      TAB SWITCH EVENT
 *****************************/
static void tabview_event_cb(lv_event_t *e)
{
    lv_obj_t *tv = lv_event_get_target(e);
    uint32_t idx = lv_tabview_get_tab_active(tv);
    if (idx < mm_count) {
        mmInst.current_mmId = idx;
        last_update_time = 0;               /* the new page now, not in up to a second */
    }
}

/* ---- mode dialog: run, stop (idle), reset after a fault ---- */

static void plc_mode_close(void)
{
    if (!pm_root) return;
    lv_obj_delete_async(pm_root);
    pm_root = pm_now = pm_run = pm_run_lbl = pm_stop = pm_stop_lbl = pm_msg = NULL;
}

static void plc_mode_close_cb(lv_event_t *e)
{
    (void)e;
    plc_mode_close();
}

static void set_label(lv_obj_t *l, const char *txt)
{
    if (strcmp(lv_label_get_text(l), txt) != 0) lv_label_set_text(l, txt);
}

static void set_enabled(lv_obj_t *btn, bool on)
{
    if (on != lv_obj_has_state(btn, LV_STATE_DISABLED)) return;
    lv_obj_set_state(btn, LV_STATE_DISABLED, !on);
    lv_obj_set_style_text_color(lv_obj_get_child(btn, 0), on ? lv_color_white() : COL_TEXT_MUTED, 0);
}

static void plc_mode_msg(const char *txt, lv_color_t col)
{
    set_label(pm_msg, txt);
    lv_obj_set_style_text_color(pm_msg, col, 0);
}

static void plc_mode_cmd_cb(lv_event_t *e)
{
    plc_view_t p;
    bool run = lv_event_get_target(e) == pm_run;
    if (!pm_root) return;
    /* what the PLC does now decides, not what was drawn */
    pv_get(&p);
    const char *cmd = run ? "run" : p.alive && p.state == 2 ? "reset" : "stop";
    if (pc_send(cmd) != 0) return;
    plc_mode_msg(run ? "Starting..." : cmd[0] == 'r' ? "Resetting..." : "Stopping...", COL_TEXT_MUTED);
    set_enabled(pm_run, false);
    set_enabled(pm_stop, false);
}

/* Called with every refresh of the PLC page. */
static void plc_mode_update(const plc_view_t *p)
{
    char msg[120] = "", buf[128];
    pc_state_t s = pc_poll(msg, sizeof(msg));
    bool busy = s == PC_BUSY;
    if (!pm_root) return;
    if (s == PC_OK) { plc_mode_close(); return; }
    if (s == PC_ERROR) {
        snprintf(buf, sizeof(buf), "Not done: %.100s", msg);
        plc_mode_msg(buf, COL_LED_RED);
    }
    if (!busy && lv_display_get_inactive_time(NULL) > PLC_MODE_CLOSE_MS) { plc_mode_close(); return; }

    const char *st = !p->alive ? "Not running" : p->state == 1 ? "Running" : p->state == 2 ? "Fault" : "Stopped";
    if (p->programs == 1) snprintf(buf, sizeof(buf), "Now: %s   Program: %s, version %u", st, p->program, p->version);
    else if (p->programs) snprintf(buf, sizeof(buf), "Now: %s   Program: %d programs, version %u", st, p->programs, p->version);
    else                  snprintf(buf, sizeof(buf), "Now: %s   No program applied", st);
    set_label(pm_now, buf);
    set_label(pm_run_lbl,  p->alive && p->state == 1 ? LV_SYMBOL_OK "  RUN" : LV_SYMBOL_PLAY "  RUN");
    set_label(pm_stop_lbl, !p->alive ? LV_SYMBOL_STOP "  STOP (idle)" :
                           p->state == 2 ? LV_SYMBOL_REFRESH "  RESET FAULT" :
                           p->state == 0 ? LV_SYMBOL_OK "  STOP (idle)" : LV_SYMBOL_STOP "  STOP (idle)");
    set_enabled(pm_run,  !busy && p->alive && p->state == 0 && p->programs > 0);
    set_enabled(pm_stop, !busy && p->alive && p->state != 0);
}

static lv_obj_t *plc_mode_button(lv_obj_t *parent, int32_t x, lv_color_t col, lv_obj_t **lbl)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 236, 84);
    lv_obj_set_pos(b, x, 84);
    lv_obj_set_style_bg_color(b, col, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_add_event_cb(b, plc_mode_cmd_cb, LV_EVENT_CLICKED, NULL);
    *lbl = lv_label_create(b);
    lv_obj_set_style_text_font(*lbl, font_large, 0);
    lv_obj_set_style_text_color(*lbl, lv_color_white(), 0);
    lv_label_set_text(*lbl, "");
    lv_obj_center(*lbl);
    return b;
}

static void plc_mode_open_cb(lv_event_t *e)
{
    (void)e;
    if (pm_root) return;

    /* dimmed screen: nothing else can be touched meanwhile */
    pm_root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(pm_root);
    lv_obj_set_size(pm_root, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_color(pm_root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(pm_root, LV_OPA_60, 0);
    lv_obj_add_flag(pm_root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(pm_root, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *box = lv_obj_create(pm_root);
    lv_obj_remove_style_all(box);
    lv_obj_add_style(box, &style_card, 0);
    lv_obj_set_style_text_font(box, font_normal, 0);
    lv_obj_set_style_pad_all(box, 20, 0);
    lv_obj_set_size(box, 540, 330);
    lv_obj_center(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(box);
    lv_obj_set_style_text_font(t, font_large, 0);
    lv_label_set_text(t, "PLC mode");
    lv_obj_set_pos(t, 0, 0);

    pm_now = lv_label_create(box);
    lv_label_set_long_mode(pm_now, LV_LABEL_LONG_DOT);
    lv_obj_set_size(pm_now, 498, 22);
    lv_obj_set_style_text_color(pm_now, COL_TEXT_MUTED, 0);
    lv_label_set_text(pm_now, "");
    lv_obj_set_pos(pm_now, 0, 42);

    pm_run  = plc_mode_button(box, 0,   lv_color_hex(0x2e8b3d), &pm_run_lbl);
    pm_stop = plc_mode_button(box, 262, lv_color_hex(0xb5402f), &pm_stop_lbl);

    t = lv_label_create(box);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(t, 498);
    lv_obj_set_style_text_color(t, COL_TEXT_MUTED, 0);
    lv_label_set_text(t, "RUN executes the program and drives the outputs.\nSTOP puts the outputs in their safe state.");
    lv_obj_set_pos(t, 0, 180);

    pm_msg = lv_label_create(box);
    lv_label_set_long_mode(pm_msg, LV_LABEL_LONG_DOT);
    lv_obj_set_size(pm_msg, 370, 22);
    lv_label_set_text(pm_msg, "");
    lv_obj_align(pm_msg, LV_ALIGN_BOTTOM_LEFT, 0, -10);

    lv_obj_t *c = lv_button_create(box);
    lv_obj_set_size(c, 116, 44);
    lv_obj_align(c, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(c, COL_TILE_BORDER, 0);
    lv_obj_set_style_shadow_width(c, 0, 0);
    lv_obj_add_event_cb(c, plc_mode_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(c);
    lv_obj_set_style_text_color(cl, COL_TEXT, 0);
    lv_label_set_text(cl, "Close");
    lv_obj_center(cl);

    plc_update();
}

/*****************************
 *      DYNAMIC UPDATES
 *****************************/

/* Store a system value through its tag, or in the plain register if there is no
 * tag table (plc-firmware not running since boot). */
static void sys_put(const char *id, uint32_t reg, uint32_t v, uint32_t words)
{
    uint16_t w[2] = { (uint16_t)v, (uint16_t)(v >> 16) };
    mdcu_tag_ref_t r;
    if (mdcu_tag_find(id, &r) != 0 || mdcu_tag_write(&r, w, words) != 0)
        (void)mdcu_write_block(reg, w, words);
}

/* Mirror system metrics into the SYS range of the pool. Called every poll
 * cycle from menu_loop() regardless of which HMI tab is active, so REST/web
 * consumers always see a live clock, uptime and heartbeat --- in particular
 * the web Device Clock must track the wall clock after NTP steps it, even
 * when the display is parked on a non-Overview screen. */
static void sys_pool_update(void)
{
    if (!mdcu_pool_is_open())
        return;

    float t = 0.0f;
    if (read_cpu_temperature_c(&t) == 0)
        sys_put("sys.cpu_temp", MDCU_SYS_CPU_TEMP_MILLIC, (uint32_t)(int32_t)(t * 1000.0f), 2);

    struct sysinfo si;
    if (sysinfo(&si) == 0)
        sys_put("sys.uptime", MDCU_SYS_UPTIME_SEC, (uint32_t)si.uptime, 2);

    sys_put("sys.epoch", MDCU_SYS_EPOCH, (uint32_t)time(NULL), 2);
    /* Heartbeat counter --- visible proof in xxd that the pool is live. */
    sys_put("sys.heartbeat", MDCU_SYS_HEARTBEAT,
            (uint16_t)(mdcu_get_u16(MDCU_SYS_HEARTBEAT) + 1U), 1);
}


/* Once a second: the status bar and the page on screen. */
static void update_active(void)
{
    nv_status(&net_now);
    bar_update();
    switch (mmInst.current_mmId) {
        case mm_overview_id:  overview_update();  break;
        case mm_plc_id:       plc_update();       break;
        case mm_protocols_id: protocols_update(); break;
        case mm_iot_id:       iot_update();       break;
        case mm_settings_id:  settings_update();  break;
        case mm_about_id:     about_update();     break;
        default: break;
    }
}

/* ********************
 *   GLOBAL FUNCTIONS
 ********************/

void menu_loop(void)
{
    uint32_t idle_time = 0;

    while (true) {
        /* I/O changes faster than once a second */
        static uint32_t plc_tick;
        if (mmInst.current_mmId == mm_plc_id && lv_tick_elaps(plc_tick) >= PLC_UPDATE_MS) {
            plc_update();
            plc_tick = lv_tick_get();
        }
        static uint32_t sv_tick;
        if (mmInst.current_mmId == mm_screens_id && lv_tick_elaps(sv_tick) >= SV_UPDATE_MS) {
            sv_update();
            sv_tick = lv_tick_get();
        }

        uint32_t now = (uint32_t)time(NULL);
        if ((now - last_update_time) >= VIEW_UPDATE_SEC) {
            /* Modbus and DLMS are polled by their own processes; the HMI just
             * reads the results from the pool (see modbus_view, dlms_view).
             * The SYS pool mirror (clock, uptime, heartbeat) stays fresh for
             * REST/web consumers on every page. */
            sys_pool_update();
            sv_second();                      /* a new pages file, trend samples: shown or not */
            update_active();
            nv_update();                      /* the network screens, while open */
            last_update_time = now;
        }

        idle_time = lv_timer_handler();
        usleep(idle_time * 1000);
    }
}

/* The side menu: icon above the name, the chosen one lit with a bar on its left. */
static void rail_style(void)
{
    lv_obj_t *bar = lv_tabview_get_tab_bar(tabview);
    lv_obj_set_style_bg_color(bar, COL_BG_TABBAR, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_border_color(bar, COL_TILE_BORDER, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_set_style_pad_row(bar, 0, 0);

    for (uint32_t i = 0; i < mm_count; i++) {
        lv_obj_t *btn = lv_tabview_get_tab_button(tabview, i);
        if (!btn) continue;
        lv_obj_set_style_radius(btn, 0, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(btn, COL_BG_TABBAR, 0);
        lv_obj_set_style_bg_color(btn, COL_BG_TAB_ACT, LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(btn, COL_TILE_PRESSED, LV_STATE_PRESSED);
        lv_obj_set_style_text_color(btn, COL_TEXT_MUTED, 0);
        lv_obj_set_style_text_color(btn, COL_ACCENT, LV_STATE_CHECKED);
        lv_obj_set_style_border_width(btn, 0, 0);
        lv_obj_set_style_border_side(btn, LV_BORDER_SIDE_LEFT, LV_STATE_CHECKED);
        lv_obj_set_style_border_color(btn, COL_ACCENT, LV_STATE_CHECKED);
        lv_obj_set_style_border_width(btn, 4, LV_STATE_CHECKED);

        lv_obj_t *name = lv_obj_get_child(btn, 0);  /* the tab view's label */
        lv_obj_set_style_text_font(name, font_small, 0);
        lv_obj_align(name, LV_ALIGN_BOTTOM_MID, 0, -8);
        lv_obj_t *icon = lv_label_create(btn);
        lv_obj_set_style_text_font(icon, font_large, 0);
        lv_label_set_text(icon, mMenu[i].mmIcon);
        lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 8);
    }
}

static void ui_build(void)
{
#if LV_USE_THEME_DEFAULT
    lv_theme_default_init(NULL,
                          COL_ACCENT, lv_palette_main(LV_PALETTE_RED),
                          theme_dark, font_normal);
#endif

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, COL_BG_SCREEN, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(scr, COL_TEXT, 0);
    lv_obj_set_style_text_font(scr, font_normal, 0);

    styles_init();
    bar_create(scr);

    tabview = lv_tabview_create(scr);
    lv_obj_set_size(tabview, LV_HOR_RES, LV_VER_RES - BAR_H);
    lv_obj_set_pos(tabview, 0, BAR_H);
    lv_tabview_set_tab_bar_position(tabview, LV_DIR_LEFT);
    lv_tabview_set_tab_bar_size(tabview, RAIL_W);
    lv_obj_set_style_bg_color(tabview, COL_BG_SCREEN, 0);

    /* pages change with the side menu only, not by swiping */
    lv_obj_t *content = lv_tabview_get_content(tabview);
    lv_obj_set_style_bg_color(content, COL_BG_SCREEN, 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_COVER, 0);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);

    for (uint32_t i = 0; i < mm_count; i++) {
        tab_pages[i] = lv_tabview_add_tab(tabview, mMenu[i].mmName);
        lv_obj_set_style_pad_all(tab_pages[i], 0, 0);
        lv_obj_clear_flag(tab_pages[i], LV_OBJ_FLAG_SCROLLABLE);
    }
    rail_style();

    nv_status(&net_now);
    overview_create (tab_pages[mm_overview_id]);
    plc_create      (tab_pages[mm_plc_id]);
    screens_create  (tab_pages[mm_screens_id]);
    protocols_create(tab_pages[mm_protocols_id]);
    iot_create      (tab_pages[mm_iot_id]);
    settings_create (tab_pages[mm_settings_id]);
    about_create    (tab_pages[mm_about_id]);

    lv_obj_add_event_cb(tabview, tabview_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* Restore the page after a rebuild */
    if (mmInst.current_mmId < mm_count)
        lv_tabview_set_active(tabview, mmInst.current_mmId, LV_ANIM_OFF);
    update_active();
}

static void ui_rebuild(void)
{
    /* everything on the screen goes; the network screens are on the top layer and stay */
    lv_obj_clean(lv_screen_active());
    ui_build();
}

void menu_create(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* DLMS is driven by the dlms-poller process; prime the read-only view so
     * the first paint has the config/pool state. */
    dv_refresh();

#if LV_FONT_MONTSERRAT_24
    font_large  = &lv_font_montserrat_24;
#else
    font_large  = LV_FONT_DEFAULT;
#endif
#if LV_FONT_MONTSERRAT_16
    font_normal = &lv_font_montserrat_16;
#else
    font_normal = LV_FONT_DEFAULT;
#endif
#if LV_FONT_MONTSERRAT_14
    font_small  = &lv_font_montserrat_14;
#else
    font_small  = LV_FONT_DEFAULT;
#endif

    /* Load persisted theme (default dark) and seed the palette */
    theme_apply(theme_load());

    mmInst.current_mmId = mm_overview_id;
    ui_build();
}
/* EOF */
