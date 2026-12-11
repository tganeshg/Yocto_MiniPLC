#ifndef REST_MQTT_H
#define REST_MQTT_H

struct mg_context;
/* MQTT publisher settings and status (design 03 §5, §7.4):
 *   GET  /api/config/mqtt          settings without the password ("passwordSet"),
 *                                  with defaults and suggested rules when never saved
 *   POST /api/config/mqtt          check, save (0600), restart mqtt-publisher;
 *                                  400 {"error": "rules[2].low: must be below high"}
 *   GET  /api/config/mqtt/status   connection, counters, per-rule counts */
void rest_mqtt_register(struct mg_context *ctx);

#endif
