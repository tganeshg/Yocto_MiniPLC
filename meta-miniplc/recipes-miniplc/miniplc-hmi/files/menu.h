/**
 * @file menu.h
 *
 */

#ifndef MENU_H
#define MENU_H

/*********************
 *      INCLUDES
 *********************/
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>

#include "modbus_view.h"
#include "dlms_view.h"
#include "plc_view.h"
#include "plc_ctl.h"
#include "lvgl/lvgl.h"

/*********************
 *      DEFINES
 *********************/

/**********************
 *      MACROS
 **********************/
#define LV_LINUX_FBDEV_DEVICE               "/dev/fb0"
#define LV_LINUX_EVDEV_POINTER_DEVICE       "/dev/input/event0"

/**********************
 *      TYPEDEFS
 **********************/
typedef enum {
    DISP_SMALL,
    DISP_MEDIUM,
    DISP_LARGE,
} disp_size_t;

typedef enum
{
    paint_static,
    paint_dynamic
}PAINT_STATE;

typedef enum
{
    mm_overview_id,
    mm_plc_id,
    mm_screens_id,          /* user-defined pages (designed on the web; later) */
    mm_protocols_id,        /* Modbus, DLMS: picked with a drop-down on the page */
    mm_iot_id,
    mm_settings_id,
    mm_about_id,
    mm_count
}MAIN_MENU_ID;

typedef struct
{
    uint32_t    mmId;
    const char *mmName;
    const char *mmIcon;     /* LV_SYMBOL_* above the name in the side menu */
}MAIN_MENU;

typedef struct
{
    lv_obj_t        *tv;
    uint32_t        current_mmId;
    PAINT_STATE     pntState;
}MAIN_MENU_INST;

/**********************
 * GLOBAL PROTOTYPES
 **********************/
void menu_loop(void);
void menu_create(void);

#endif /*MENU_H*/
