/*
 * api/mqtt.js --- MQTT publisher settings and status (design 03 §5, §7.4, §9).
 *
 *   GET  /api/config/mqtt          settings; never the password, only `passwordSet`.
 *                                  Before the first save: `saved: false` and the
 *                                  suggested rules (one per tag group). Also
 *                                  `defaults` {clientId, baseTopic, sparkplugClientId,
 *                                  edgeNodeId, groupId, minIntervalMs}, `limits`, and
 *                                  `tagGroups` (the groups there are now). Design 04:
 *                                  `json` {enabled} and `sparkplug` {enabled, clientId,
 *                                  groupId, edgeNodeId, primaryHostId, groups,
 *                                  minIntervalMs, deadbands}.
 *   POST /api/config/mqtt          the same shape; 400 {error: "rules[0].low: must be
 *                                  below high"}. Leaving out `password` keeps the
 *                                  stored one, "" clears it. Restarts mqtt-publisher.
 *   GET  /api/config/mqtt/status   { running, enabled, state: connected | connecting |
 *                                  error | off | stopped, broker, clientId, baseTopic,
 *                                  err, errText, sent, buffered, capacity, dropped,
 *                                  tooBig, connects, lastOkMs, clockSet,
 *                                  rules: [{ name, enabled, topic, fired, suppressed,
 *                                  lastFiredMs, tags }] }
 * No demo fallback: when the device does not answer, the page says so.
 */
import { api } from "./client.js";

export const getMqttConfig = () => api.get("/config/mqtt");
export const getMqttStatus = () => api.get("/config/mqtt/status");

/** Sends the settings. `password`: undefined keeps the stored one, "" clears it. */
export function saveMqttConfig(cfg, password, tlsFiles) {
  const { passwordSet, defaults, limits, saved, fileError, tagGroups, tlsFiles: _stored, ...body } = cfg;   // eslint-disable-line no-unused-vars
  delete body.password;
  if (password !== undefined) body.password = password;
  if (tlsFiles && Object.keys(tlsFiles).length) body.tlsFiles = tlsFiles;   // PEM text; "" removes
  body.rules = (body.rules || []).map(({ _key, ...r }) => r);                // eslint-disable-line no-unused-vars
  return api.post("/config/mqtt", body, { timeout: 15000 });
}
