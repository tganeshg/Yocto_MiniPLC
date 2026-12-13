/*
 * api/netcfg.js --- network settings (plc-firmware rest_netcfg.c; the display uses the
 * same settings through flexidon_net).
 *
 *   GET  /api/config/network         { hostname, ethernet: { mode, address, netmask, gateway, dns },
 *                                      wifi: { role, country, client: { ssid, security, hidden,
 *                                      passwordSet, mode, ... }, hotspot: { ssid, passwordSet,
 *                                      channel, address } }, pendingSeconds, confirmSeconds }
 *   POST /api/config/network         any part of that; an empty password keeps the saved one.
 *                                      Applied at once, undone after confirmSeconds unless kept.
 *   POST /api/config/network/keep | /undo
 *   GET  /api/config/network/scan    { networks: [{ ssid, signal, security, freq }], error? }
 *   GET  /api/config/network/status  { wifi: { present, role, state, ssid, signal, clients },
 *                                      can: [{ name, state }], pendingSeconds }
 */
import { api } from "./client.js";

export const getNetConfig = () => api.get("/config/network");
export const saveNetConfig = (part) => api.post("/config/network", part, { timeout: 15000 });
export const keepNet = () => api.post("/config/network/keep", {});
export const undoNet = () => api.post("/config/network/undo", {}, { timeout: 15000 });
export const scanWifi = () => api.get("/config/network/scan", { timeout: 20000 });
export const getNetStatus = () => api.get("/config/network/status");
