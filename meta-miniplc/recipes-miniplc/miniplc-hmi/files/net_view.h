/**
 * @file net_view.h
 * Network settings on the display (Settings > NETWORK): a list (Ethernet, Wi-Fi, CAN,
 * device name) and an editor for each, with the on-screen keyboard. The same settings
 * as the web page (net-common/flexidon_net); saved here they are applied at once, with
 * no minute to keep them, since the display cannot lose the device. A change from the
 * web page that waits to be kept can be kept or undone here.
 *
 * Slow work (searching Wi-Fi networks, applying, reading the Wi-Fi state) runs the
 * flexidon-net command in a thread of its own; the screen never waits for it.
 */
#ifndef NET_VIEW_H
#define NET_VIEW_H

#include <stdbool.h>
#include <stddef.h>
#include "lvgl/lvgl.h"

typedef struct {
    lv_color_t bg, tile, border, pressed, accent, text, muted, green, yellow, red;
    const lv_font_t *font, *font_large;
} nv_theme_t;

typedef enum { NV_LIST = 0, NV_ETH, NV_WIFI, NV_CAN, NV_NAME } nv_page_t;

/* Opens the screens (over everything) at page. */
void nv_open(const nv_theme_t *th, nv_page_t page);
bool nv_is_open(void);
/* Once a second from the main loop: state, search results, countdown. */
void nv_update(void);
/* For the Settings tile: value Ethernet's address, sub "automatic, Wi-Fi off". */
void nv_summary(char *value, size_t vn, char *sub, size_t sn);

/* For the status bar and the Overview: what Ethernet and Wi-Fi do now. */
typedef struct {
    bool eth_link;                  /* cable in (carrier) */
    char eth_ip[16];                /* "" without an address */
    int  wifi;                      /* fxn_wifi_t: 0 off, 1 network, 2 hotspot */
    char wifi_ip[16];               /* "" while not connected / hotspot not up */
    char ssid[33];                  /* the network (wifi 1) */
    char name[64];                  /* device name */
} nv_status_t;
void nv_status(nv_status_t *s);

#endif
