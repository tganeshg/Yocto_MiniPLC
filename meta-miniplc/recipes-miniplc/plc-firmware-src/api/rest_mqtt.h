#ifndef REST_MQTT_H
#define REST_MQTT_H

struct mg_context;
/* Settings and status of the two MQTT services, each with its own broker, login
 * and certificates: JSON by rules (design 03 §5, §7.4) and Sparkplug B (design 04
 * §5). Same calls for both, with "sparkplug" in place of "mqtt" for the second;
 * a save restarts only its own service:
 *   GET  /api/config/mqtt          settings without the password ("passwordSet"),
 *                                  with defaults and suggested rules when never saved
 *   POST /api/config/mqtt          check, save (0600), restart mqtt-publisher;
 *                                  400 {"error": "rules[2].low: must be below high"}
 *   GET  /api/config/mqtt/status   connection, counters; per-rule counts or the node's state */
void rest_mqtt_register(struct mg_context *ctx);

#endif
