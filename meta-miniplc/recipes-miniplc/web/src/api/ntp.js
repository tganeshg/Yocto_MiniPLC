/*
 * api/ntp.js --- NTP (time synchronisation) configuration + status.
 *
 * Backed by chronyd on the device. The firmware (civetweb) exposes:
 *   GET  /api/config/ntp         -> { enabled, servers:[...], syncIntervalSec }
 *   POST /api/config/ntp         (same shape) -> 204; rewrites chrony.conf +
 *                                                 restarts chronyd
 *   GET  /api/config/ntp/status  -> { synchronized, server, stratum,
 *                                     offsetSec, lastSyncSec }
 *   POST /api/config/ntp/sync    -> 204; forces an immediate correction
 *                                        (chronyc makestep)
 *
 * Until those endpoints land, every call transparently falls back to demo
 * data and reports `source:"demo"` so the UI can badge it honestly. When the
 * firmware ships, nothing in the UI changes --- only `source` flips to "live".
 */
import { api } from "./client.js";

const CFG_PATH = "/config/ntp";
const STATUS_PATH = "/config/ntp/status";
const SYNC_PATH = "/config/ntp/sync";

// Friendly sync-interval choices. Values are seconds (powers of two so the
// firmware can map them straight onto chrony's log2 minpoll/maxpoll).
export const SYNC_INTERVALS = [
  { sec: 64,   label: "Every 64 s" },
  { sec: 128,  label: "Every 128 s" },
  { sec: 256,  label: "Every 256 s" },
  { sec: 512,  label: "Every 512 s" },
  { sec: 1024, label: "Every ~17 min" },
  { sec: 2048, label: "Every ~34 min" },
  { sec: 4096, label: "Every ~68 min" },
];

const DEMO_CONFIG = {
  enabled: true,
  servers: ["0.pool.ntp.org", "1.pool.ntp.org"],
  syncIntervalSec: 1024,
};

const DEMO_STATUS = {
  synchronized: true,
  server: "0.pool.ntp.org",
  stratum: 2,
  offsetSec: 0.0034,
  lastSyncSec: 0,
};

/* ---- normalization ------------------------------------------------------ */

function normConfig(d) {
  const servers = Array.isArray(d?.servers)
    ? d.servers.map((s) => String(s).trim()).filter(Boolean)
    : [];
  return {
    enabled: !!d?.enabled,
    servers: servers.length ? servers : [""], // always show at least one row
    syncIntervalSec: Number(d?.syncIntervalSec ?? 1024),
  };
}

// Wire shape the firmware validates. Blank server rows are dropped.
function toWire(config) {
  return {
    enabled: !!config.enabled,
    servers: (config.servers || []).map((s) => String(s).trim()).filter(Boolean),
    syncIntervalSec: Number(config.syncIntervalSec),
  };
}

/* ---- public API --------------------------------------------------------- */

/** @returns {Promise<{config:object, source:"live"|"demo"}>} */
export async function getNtpConfig() {
  try {
    const d = await api.get(CFG_PATH);
    if (d && typeof d === "object") return { config: normConfig(d), source: "live" };
    throw new Error("unexpected NTP config payload");
  } catch {
    return { config: normConfig(DEMO_CONFIG), source: "demo" };
  }
}

/** Persist config; firmware rewrites chrony.conf and restarts chronyd. */
export async function saveNtpConfig(config) {
  await api.post(CFG_PATH, toWire(config));
}

/** @returns {Promise<{status:object, source:"live"|"demo"}>} */
export async function getNtpStatus() {
  try {
    const d = await api.get(STATUS_PATH);
    if (d && typeof d === "object") {
      return {
        status: {
          synchronized: !!d.synchronized,
          server:       String(d.server ?? ""),
          stratum:      Number(d.stratum ?? 0),
          offsetSec:    Number(d.offsetSec ?? 0),
          lastSyncSec:  Number(d.lastSyncSec ?? 0),
        },
        source: "live",
      };
    }
    throw new Error("unexpected NTP status payload");
  } catch {
    return { status: DEMO_STATUS, source: "demo" };
  }
}

/** Force an immediate clock correction (chronyc makestep). */
export async function syncNtpNow() {
  await api.post(SYNC_PATH, {});
}
