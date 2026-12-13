/*
 * api/system.js --- the device and its software. The display reads the same files
 * (flexidon_about).
 *
 *   GET /api/system/about        for customers: { product, tagline, version, releaseDate,
 *                                model, hwRev, serial, ip, mac, manufacturer,
 *                                supportEmail, supportWeb, copyrightYear }
 *   GET /api/system/diagnostics  for service: { version, release, buildTime, commit,
 *                                kernel, realtime, os, board, boardSerial, hostname,
 *                                parts: [{ id, name, version, build, running: true |
 *                                false | "some" | null, services: [bool], differs }],
 *                                partsDiffer }
 *   GET /api/system/licenses     { product, sourceOfferEmail,
 *                                components: [{ name, version, license, files: [..] }] }
 *   GET /api/system/licenses?name=&file=   one license text (text/plain)
 */
import { api, ApiError } from "./client.js";

export const getAbout = () => api.get("/system/about");
export const getDiagnostics = () => api.get("/system/diagnostics");
export const getLicenses = () => api.get("/system/licenses", { timeout: 15000 });

export async function getLicenseText(name, file) {
  const q = new URLSearchParams({ name, file });
  const res = await fetch(`/api/system/licenses?${q}`);
  if (!res.ok) throw new ApiError(`HTTP ${res.status}`, res.status);
  return res.text();
}
