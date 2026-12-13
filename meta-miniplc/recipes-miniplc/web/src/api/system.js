/*
 * api/system.js --- the device and its software, for the About page and the Overview
 * device card. The display's About tab reads the same files (flexidon_about).
 *
 *   GET /api/system/about  { product, version, release, buildTime, commit, kernel,
 *                            realtime, os, model, serial, mac, hostname,
 *                            parts: [{ id, name, version, build, running: true | false |
 *                                      "some" | null, services: [bool], differs }],
 *                            partsDiffer, license, licenseNote,
 *                            credits: [{ name, version, license, usedBy }] }
 */
import { api } from "./client.js";

export const getAbout = () => api.get("/system/about");
