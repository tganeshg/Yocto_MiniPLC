/**
 * @file mqtt_view.h
 * Read-only view of the two MQTT services for the HMI (design 03 §9, design 04 §9).
 *
 * JSON and Sparkplug B are processes of their own, each with its own broker. The HMI
 * shows their state from the pool (MDCU_SYS_MQT_* and MDCU_SYS_SPB_*) and the broker
 * and topic from the settings files (via mqtt-common). Settings are changed in the
 * browser.
 */
#ifndef MQTT_VIEW_H
#define MQTT_VIEW_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { MQV_JSON = 0, MQV_SPARKPLUG } mqv_which_t;

typedef struct {
    bool     configured;      /* the settings file exists */
    bool     enabled;         /* switched on in the settings */
    bool     running;         /* the process refreshes its liveness stamp */
    bool     connected;
    bool     clock_unset;     /* JSON only */
    uint16_t err;             /* MDCU_MQT_ERR_* of the last failure */
    uint16_t items;           /* JSON: rules switched on; Sparkplug: metrics */
    uint16_t devices;         /* Sparkplug only */
    uint16_t buffered;
    uint32_t sent, dropped, last_ok_sec;
    char     broker[280];     /* host:port */
    char     topic[180];      /* JSON: base topic; Sparkplug: spBv1.0/<group>/<node> */
} mqtt_view_t;

/* Settings re-read when the file changes; pool read every call. */
void mqv_get(mqv_which_t which, mqtt_view_t *out);
/* "Refused" for MDCU_MQT_ERR_REFUSED, ... */
const char *mqv_err_text(uint16_t err);

#endif
