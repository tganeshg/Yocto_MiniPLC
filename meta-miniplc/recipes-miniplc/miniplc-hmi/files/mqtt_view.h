/**
 * @file mqtt_view.h
 * Read-only view of the MQTT publisher for the HMI (design 03 §9).
 *
 * The publisher is its own process (mqtt-publisher). The HMI shows its state from
 * the pool (MDCU_SYS_MQT_*) and the broker and base topic from the settings file
 * (/etc/plc/mqtt.json, via mqtt-common). Settings are changed in the browser.
 */
#ifndef MQTT_VIEW_H
#define MQTT_VIEW_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool     configured;      /* the settings file exists */
    bool     enabled;         /* MQTT switched on in the settings */
    bool     running;         /* the publisher refreshes its liveness stamp */
    bool     connected;
    bool     clock_unset;
    uint16_t err;             /* MDCU_MQT_ERR_* of the last failure */
    uint16_t rules;           /* rules switched on */
    uint32_t sent, dropped, last_ok_sec, last_fire_sec;
    uint16_t buffered;
    char     broker[280];     /* host:port */
    char     base_topic[180];
} mqtt_view_t;

/* Settings re-read when the file changes; pool read every call. */
void mqv_get(mqtt_view_t *out);
/* "Connection refused" for MDCU_MQT_ERR_REFUSED, ... */
const char *mqv_err_text(uint16_t err);

#endif
