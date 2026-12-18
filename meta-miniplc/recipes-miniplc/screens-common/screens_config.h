/*
 * screens_config.h --- user pages for the display (design 05 §5, §6).
 *
 * One parser and one set of checks, shared by plc-firmware (checks a PUT, answers
 * 400 with the reason, writes the file) and the HMI (reads the file and draws
 * the pages). No pool, no LVGL; the only I/O is scr_load() and scr_save().
 *
 * /etc/plc/screens.json (mode 0644, no secrets):
 *   { "version": 1,
 *     "pages": [ { "name": "Pump station 1",
 *                  "objects": [ { "type": "number", "x": 8, "y": 40, "w": 160, "h": 60,
 *                                 "tag": "modbus1.level", "label": "Tank level", ... } ] } ] }
 *
 * Objects (positions and sizes in display pixels, inside SCR_CANVAS_W x SCR_CANVAS_H;
 * drawn in the order of the list, so a later object lies on top):
 *
 *   type        needs                       may have
 *   text        text                        size, color
 *   number      tag                         label, unit, decimals, size, color
 *   text_value  tag                         label, size, color
 *   lamp        tag                         label, size, onColor, offColor, limit (on when value >= limit;
 *                                           without: on when not 0)
 *   bar         tag, min < max              label, unit, decimals, color
 *   gauge       tag, min < max              label, unit, decimals, bands [ {from, to, color} ] (up to 4)
 *   trend       tags (1 to 4), min < max    label, minutes (1 to 10, default 10)
 *   picture     picture                     -
 *   button      tag "plc.*", label, action  value (action "set"), color
 *                 "set" | "toggle"
 *   input       tag "plc.*", min < max      label, unit, decimals, size
 *
 * size: text size in pixels, 14, 16, 24, 32 or 48 (default 16). Colors "#rrggbb".
 * decimals: 0 to 6; absent: as the tag gives it. unit: absent: the tag's unit.
 * Unknown keys are ignored. Tags are checked for form only, not that they exist:
 * a device may be added later, and the display shows "no tag" until then.
 * Buttons and inputs may only name PLC variables ("plc.*", design 05 §7).
 */
#ifndef SCREENS_CONFIG_H
#define SCREENS_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct json_object;

#ifndef SCR_CONFIG_FILE
#define SCR_CONFIG_FILE    "/etc/plc/screens.json"
#endif
#ifndef SCR_PICTURE_DIR
#define SCR_PICTURE_DIR    "/etc/plc/screens"       /* <picture>.bin, design 05 §12 decision 5 */
#endif
#define SCR_VERSION        1

#define SCR_MAX_PAGES      128
#define SCR_MAX_OBJECTS    64       /* per page */
#define SCR_CANVAS_W       716      /* the display's page area less the page bar */
#define SCR_CANVAS_H       400
#define SCR_MIN_SIZE       8        /* smallest width or height of an object */
#define SCR_MAX_FILE       (4 * 1024 * 1024)

#define SCR_NAME_LEN       33       /* page name, 32 bytes + NUL */
#define SCR_LABEL_LEN      49
#define SCR_TEXT_LEN       129
#define SCR_UNIT_LEN       17
#define SCR_TAG_LEN        64       /* = MDCU_TAG_ID_LEN */
#define SCR_PICTURE_LEN    33       /* a-z 0-9 _ -, 32 + NUL */
#define SCR_MAX_TREND_TAGS 4
#define SCR_MAX_BANDS      4
#define SCR_MAX_DECIMALS   6
#define SCR_TREND_MINUTES  10       /* longest and default, design 05 §12 decision 4 */
#define SCR_DEFAULT_SIZE   16
#define SCR_WRITE_PREFIX   "plc."

#define SCR_DEFAULT_ON     0x4CAF50u  /* lamp colors */
#define SCR_DEFAULT_OFF    0x4A515Cu

typedef enum {
    SCR_TEXT = 0, SCR_NUMBER, SCR_TEXT_VALUE, SCR_LAMP, SCR_BAR,
    SCR_GAUGE, SCR_TREND, SCR_PICTURE, SCR_BUTTON, SCR_INPUT,
    SCR_TYPE_COUNT
} scr_type_t;

typedef enum { SCR_ACT_SET = 0, SCR_ACT_TOGGLE } scr_action_t;

typedef struct {
    double   from, to;
    uint32_t color;                         /* 0xRRGGBB */
} scr_band_t;

typedef struct {
    scr_type_t   type;
    int16_t      x, y, w, h;
    uint8_t      size;                      /* text size in pixels */
    int8_t       decimals;                  /* -1: as the tag gives it */
    bool         has_color;
    uint32_t     color;                     /* 0xRRGGBB, if has_color */
    uint32_t     on_color, off_color;       /* lamp */
    bool         has_limit;                 /* lamp */
    double       limit;
    double       min, max;                  /* bar, gauge, trend, input */
    scr_action_t action;                    /* button */
    double       value;                     /* button, action "set" */
    uint8_t      minutes;                   /* trend */
    uint8_t      n_tags;                    /* 1 for objects with "tag", 1..4 for a trend */
    char         tags[SCR_MAX_TREND_TAGS][SCR_TAG_LEN];
    uint8_t      n_bands;                   /* gauge */
    scr_band_t   bands[SCR_MAX_BANDS];
    char         label[SCR_LABEL_LEN];
    char         text[SCR_TEXT_LEN];        /* text */
    char         unit[SCR_UNIT_LEN];        /* "" = the tag's unit */
    char         picture[SCR_PICTURE_LEN];  /* picture */
} scr_object_t;

typedef struct {
    char     name[SCR_NAME_LEN];
    uint32_t first;                         /* index into scr_config_t.objects */
    uint32_t count;
} scr_page_t;

typedef struct {
    uint32_t      n_pages;
    scr_page_t    pages[SCR_MAX_PAGES];
    uint32_t      n_objects;                /* all pages together */
    scr_object_t *objects;                  /* malloc'd; NULL when there are none */
} scr_config_t;

/* No pages, nothing allocated. Every config must start like this. */
void scr_init(scr_config_t *c);
/* Frees the objects and goes back to scr_init(). */
void scr_free(scr_config_t *c);

/* Check a document and fill c (which must be initialized; its old content is freed).
 * Returns 0, or -1 with c empty and err = "pages[2].objects[5].max: must be more than min". */
int scr_parse(struct json_object *doc, scr_config_t *c, char *err, size_t errlen);

/* Read and check a file. A missing file gives no pages and returns 0. */
int scr_load(const char *path, scr_config_t *c, char *err, size_t errlen);

/* Back to a document: only the keys that apply to each type, defaults written out. */
struct json_object *scr_to_json(const scr_config_t *c);

/* Write the config to path all at once (path.new, fsync, rename), mode 0644, so a
 * reader sees the old file or the new one, never half of one. Returns 0 or -1. */
int scr_save(const char *path, const scr_config_t *c, char *err, size_t errlen);

/* The objects of page i (count in *n), or NULL if i is not a page. */
const scr_object_t *scr_page_objects(const scr_config_t *c, uint32_t i, uint32_t *n);

/* True for objects that change a value (button, input). */
bool scr_writes(const scr_object_t *o);

/* "number", ...; NULL for an unknown type. */
const char *scr_type_name(scr_type_t t);

/* ---- pictures (design 05 §12 decision 5) -------------------------------------
 * <SCR_PICTURE_DIR>/<name>.bin, made by the web page from a PNG or JPG, already at
 * the size it is shown, in the display's own format so the HMI needs no decoder:
 *   16-byte header, little endian: "FXP1", uint16 w, uint16 h, uint32 format (1),
 *   uint32 0; then w*h RGB565 pixels (2 bytes each, little endian), then w*h alpha
 *   bytes (LVGL's RGB565A8). */
#define SCR_PIC_MAGIC        "FXP1"
#define SCR_PIC_HEADER       16
#define SCR_PIC_RGB565A8     1
#define SCR_PIC_MAX_BYTES    (1024 * 1024)
#define SCR_PIC_MAX_TOTAL    (8 * 1024 * 1024)
#define SCR_PIC_SUFFIX       ".bin"

/* Check a picture file in memory: 0 with its size, or -1 and the reason. */
int scr_picture_check(const void *data, size_t n, uint16_t *w, uint16_t *h, char *err, size_t errlen);
/* a-z 0-9 _ -, 1 to 32 characters. */
bool scr_picture_name_ok(const char *name);

#endif
