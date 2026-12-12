/*
 * api/mqtt.js --- settings and status of the two MQTT services (design 03 §5, §7.4,
 * design 04 §5): JSON and Sparkplug B, each with its own broker. A save restarts
 * only that service.
 *
 *   GET  /api/config/mqtt          settings; never the password, only `passwordSet`.
 *                                  Before the first save: `saved: false` and the
 *                                  suggested rules (one per tag group). Also
 *                                  `defaults` {clientId, baseTopic} and `limits`.
 *   POST /api/config/mqtt          the same shape; 400 {error: "rules[0].low: must be
 *                                  below high"}. Leaving out `password` keeps the
 *                                  stored one, "" clears it. Restarts mqtt-publisher.
 *   GET  /api/config/mqtt/status   { running, enabled, state: connected | connecting |
 *                                  error | off | stopped, broker, clientId, baseTopic,
 *                                  err, errText, sent, buffered, capacity, dropped,
 *                                  tooBig, connects, lastOkMs, clockSet,
 *                                  rules: [{ name, enabled, topic, fired, suppressed,
 *                                  lastFiredMs, tags }] }
 *   GET/POST /api/config/sparkplug   the same broker fields, then groupId, edgeNodeId,
 *                                  primaryHostId, groups, minIntervalMs, deadbands;
 *                                  GET adds `defaults` and `tagGroups` (there now)
 *   GET  /api/config/sparkplug/status  as above without rules, state also "online" |
 *                                  "waiting for host"; groupId, edgeNodeId, bdSeq,
 *                                  metrics, devices, births, rebirths, lastBirthMs,
 *                                  primaryHostId, hostOnline
 * No demo fallback: when the device does not answer, the page says so.
 */
import { api } from "./client.js";

export const getMqttConfig = () => api.get("/config/mqtt");
export const getMqttStatus = () => api.get("/config/mqtt/status");

export const getSparkplugConfig = () => api.get("/config/sparkplug");
export const getSparkplugStatus = () => api.get("/config/sparkplug/status");

/* `password`: undefined keeps the stored one, "" clears it. */
function bodyOf(cfg, password, tlsFiles) {
  const { passwordSet, defaults, limits, saved, fileError, tagGroups, tlsFiles: _stored, ...body } = cfg;   // eslint-disable-line no-unused-vars
  delete body.password;
  if (password !== undefined) body.password = password;
  if (tlsFiles && Object.keys(tlsFiles).length) body.tlsFiles = tlsFiles;   // PEM text; "" removes
  return body;
}

export function saveMqttConfig(cfg, password, tlsFiles) {
  const body = bodyOf(cfg, password, tlsFiles);
  body.rules = (body.rules || []).map(({ _key, ...r }) => r);                // eslint-disable-line no-unused-vars
  return api.post("/config/mqtt", body, { timeout: 15000 });
}

export const saveSparkplugConfig = (cfg, password, tlsFiles) =>
  api.post("/config/sparkplug", bodyOf(cfg, password, tlsFiles), { timeout: 15000 });
