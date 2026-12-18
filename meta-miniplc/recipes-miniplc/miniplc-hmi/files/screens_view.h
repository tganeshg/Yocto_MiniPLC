/**
 * @file screens_view.h
 * The user's own pages on the touchscreen (design 05 §7, §8): built from
 * /etc/plc/screens.json (screens-common), one page at a time, values from the tag
 * table with their quality. Buttons and number inputs change PLC variables through
 * plc-runtime (plc_ctl), after a Yes/No question; nothing else is written.
 */
#ifndef SCREENS_VIEW_H
#define SCREENS_VIEW_H

#include "lvgl/lvgl.h"
#include <stdbool.h>
#include <stdint.h>

#define SV_PAGE_W 716               /* the tab's page area: canvas 716 x 400 + page bar 40 */
#define SV_PAGE_H 440
#define SV_UPDATE_MS 500            /* values, while Screens is shown (design 05 §12 decision 7) */

/* The menu's palette and fonts; the page is built again when the theme changes. */
typedef struct {
    lv_color_t bg, card, border, pressed, accent, text, muted, green, yellow, red, off;
    const lv_font_t *font[5];       /* 14, 16, 24, 32, 48 */
} sv_theme_t;

/* Build (or rebuild) the Screens tab in parent. Keeps the page shown and the trends. */
void sv_create(lv_obj_t *parent, const sv_theme_t *theme);
/* Every SV_UPDATE_MS while Screens is shown: values, the answer to a change. */
void sv_update(void);
/* Every second, shown or not: looks for a new file, samples the trends. */
void sv_second(void);
/* Show page i (0 = the first); false if there is none. */
bool sv_show_page(uint32_t i);
/* Open the page list (true) or close it. */
void sv_list(bool open);

/* For the tests (tests/hmi/hmi_shot), as a finger would: tap object i of the page shown
 * (1 tapped, 0 it is greyed out, -1 no such button or input), type into the open keypad and press OK, press Yes
 * in the open question. sv_test_state(): 0 nothing open, 1 keypad, 2 question,
 * 3 waiting for the PLC; the question's text in msg. */
int  sv_test_tap(uint32_t i);
void sv_test_keypad(const char *s);
void sv_test_yes(void);
int  sv_test_state(char *msg, size_t n);

#endif
