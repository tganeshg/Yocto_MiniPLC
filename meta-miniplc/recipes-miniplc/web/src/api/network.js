/*
 * api/network.js --- the device's network as it is now (read only).
 *
 *   GET /api/system/network -> { hostname, interfaces: [{ name, kind, mac, state,
 *       carrier, speedMbit, ipv4: [{ address, netmask, prefix }], gateway, config }],
 *       defaultRoute: { gateway, interface } | null, dns: [..] }
 *
 * No demo fallback on purpose: a made-up address is worse than none, so errors
 * reach the caller and the page says the device did not answer.
 */
import { api } from "./client.js";

export const getNetwork = () => api.get("/system/network");
