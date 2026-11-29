/*
 * api/dlms.js --- DLMS/COSEM master config (read list) + live status.
 *
 * Backed by the firmware REST server (plc-firmware), same shape as api/modbus.js:
 *   GET  /api/config/dlms/master         -> { connection:{...}, reads:[...] }
 *   POST /api/config/dlms/master         (same shape) -> 204, restarts dlms-poller
 *   GET  /api/config/dlms/master/status  -> { connected, enabled, pollerRunning,
 *                                             errorCount, successCount,
 *                                             lastUpdateSec }
 *   `connected` is false whenever the poller is not running. The pool keeps the
 *   last values, so show them as live only while `connected`.
 *
 * The poller is its own process (dlms-poller); it shares live state through the
 * register pool, which is also where the values land (see decodeWords()).
 *
 * Config document:
 *   connection: { enabled, ip, port, clientAddress, serverAddress,
 *                 authentication: "none"|"low", pollMs, passwordSet }
 *     - the LOW-auth password is write-only: GET never returns it (only
 *       `passwordSet`), and an empty password on POST keeps the stored one.
 *   reads[]:    { name, enabled, obis, objectType: "register"|"data",
 *                 attribute, dataType, multiplier, unit, poolAddress }
 *
 * getDlmsConfig()/getDlmsStatus() fall back to a demo payload when the endpoint
 * is unreachable and tag the result `source: "live" | "demo"` (mirrors modbus.js).
 */

import { api } from "./client.js";

const CFG_PATH = "/config/dlms/master";
const STATUS_PATH = "/config/dlms/master/status";

export const DATA_TYPES = [
  { id: "uint16",  label: "Unsigned 16", words: 1 },
  { id: "int16",   label: "Signed 16",   words: 1 },
  { id: "uint32",  label: "Unsigned 32", words: 2 },
  { id: "int32",   label: "Signed 32",   words: 2 },
  { id: "uint64",  label: "Unsigned 64", words: 4 },
  { id: "int64",   label: "Signed 64",   words: 4 },
  { id: "float32", label: "Float 32",    words: 2 },
  { id: "float64", label: "Float 64",    words: 4 },
];
export const DT = Object.fromEntries(DATA_TYPES.map((d) => [d.id, d]));

// Common IEC 62056-6-1 OBIS codes, to save typing.
export const OBIS_PRESETS = [
  { label: "Active energy import (total)", obis: "1.0.1.8.0.255",  unit: "Wh", dataType: "uint32", multiplier: 1 },
  { label: "Active energy export (total)", obis: "1.0.2.8.0.255",  unit: "Wh", dataType: "uint32", multiplier: 1 },
  { label: "Active power import",          obis: "1.0.1.7.0.255",  unit: "W",  dataType: "uint32", multiplier: 1 },
  { label: "Voltage L1",                   obis: "1.0.32.7.0.255", unit: "V",  dataType: "uint16", multiplier: 0.1 },
  { label: "Voltage L2",                   obis: "1.0.52.7.0.255", unit: "V",  dataType: "uint16", multiplier: 0.1 },
  { label: "Voltage L3",                   obis: "1.0.72.7.0.255", unit: "V",  dataType: "uint16", multiplier: 0.1 },
  { label: "Current L1",                   obis: "1.0.31.7.0.255", unit: "A",  dataType: "uint16", multiplier: 0.01 },
  { label: "Current L2",                   obis: "1.0.51.7.0.255", unit: "A",  dataType: "uint16", multiplier: 0.01 },
  { label: "Current L3",                   obis: "1.0.71.7.0.255", unit: "A",  dataType: "uint16", multiplier: 0.01 },
  { label: "Frequency",                    obis: "1.0.14.7.0.255", unit: "Hz", dataType: "uint16", multiplier: 0.01 },
];

const DEMO_CONFIG = {
  connection: {
    enabled: false, ip: "", port: 4059, clientAddress: 16, serverAddress: 1,
    authentication: "none", pollMs: 2000, passwordSet: false,
  },
  reads: [],
};
const DEMO_STATUS = { connected: false, enabled: false, pollerRunning: true, errorCount: 0, successCount: 0, lastUpdateSec: 0 };

/* ---- normalization ------------------------------------------------------ */

let _rid = 0;
const nextRid = () => `d${Date.now().toString(36)}${(++_rid).toString(36)}`;

function normConn(c) {
  c = c || {};
  return {
    enabled:        !!c.enabled,
    ip:             String(c.ip ?? ""),
    port:           Number(c.port ?? 4059),
    clientAddress:  Number(c.clientAddress ?? 16),
    serverAddress:  Number(c.serverAddress ?? 1),
    authentication: c.authentication === "low" ? "low" : "none",
    pollMs:         Number(c.pollMs ?? 2000),
    passwordSet:    !!c.passwordSet,
    password:       "",   // write-only; filled only when the user types one
  };
}

function normRead(r) {
  r = r || {};
  return {
    id:          r.id != null ? String(r.id) : nextRid(),   // UI-only (React keys)
    name:        String(r.name ?? ""),
    enabled:     r.enabled == null ? true : !!r.enabled,
    obis:        String(r.obis ?? ""),
    objectType:  r.objectType === "data" ? "data" : "register",
    attribute:   Number(r.attribute ?? 2),
    dataType:    DT[r.dataType] ? r.dataType : "uint32",
    multiplier:  Number(r.multiplier ?? 1),
    unit:        String(r.unit ?? ""),
    poolAddress: Number(r.poolAddress ?? 6000),
  };
}

function normConfig(d) {
  return {
    connection: normConn(d?.connection),
    reads: Array.isArray(d?.reads) ? d.reads.map(normRead) : [],
  };
}

function toWire(config) {
  const c = config.connection || {};
  const conn = {
    enabled:        !!c.enabled,
    ip:             String(c.ip ?? "").trim(),
    port:           Number(c.port),
    clientAddress:  Number(c.clientAddress),
    serverAddress:  Number(c.serverAddress),
    authentication: c.authentication === "low" ? "low" : "none",
    pollMs:         Number(c.pollMs),
  };
  // Only send a password if the user typed one; otherwise the firmware keeps
  // the stored value.
  if (conn.authentication === "low" && c.password) conn.password = String(c.password);
  return {
    connection: conn,
    reads: (config.reads || []).map((r) => ({
      name:        String(r.name ?? "").trim(),
      enabled:     !!r.enabled,
      obis:        String(r.obis ?? "").trim(),
      objectType:  r.objectType === "data" ? "data" : "register",
      attribute:   Number(r.attribute),
      dataType:    r.dataType,
      multiplier:  Number(r.multiplier),
      unit:        String(r.unit ?? "").trim(),
      poolAddress: Number(r.poolAddress),
    })),
  };
}

/* ---- public API --------------------------------------------------------- */

export async function getDlmsConfig() {
  try {
    const d = await api.get(CFG_PATH);
    if (d && typeof d === "object") return { config: normConfig(d), source: "live" };
    throw new Error("unexpected dlms config payload");
  } catch {
    return { config: normConfig(DEMO_CONFIG), source: "demo" };
  }
}

/** Persist; the firmware validates, writes the file and restarts dlms-poller.
 *  Throws ApiError (message carries the server's `{error}`) on a 4xx/5xx. */
export async function saveDlmsConfig(config) {
  await api.post(CFG_PATH, toWire(config));
}

export async function getDlmsStatus() {
  try {
    const d = await api.get(STATUS_PATH);
    if (d && typeof d === "object") {
      return {
        status: {
          connected:     !!d.connected,
          enabled:       !!d.enabled,
          pollerRunning: d.pollerRunning !== false,
          errorCount:    Number(d.errorCount ?? 0),
          successCount:  Number(d.successCount ?? 0),
          lastUpdateSec: Number(d.lastUpdateSec ?? 0),
        },
        source: "live",
      };
    }
    throw new Error("unexpected dlms status payload");
  } catch {
    return { status: { ...DEMO_STATUS }, source: "demo" };
  }
}

/** Badge for a status: { state: "ok"|"warn"|"err", text }. */
export function dlmsBadge(st) {
  if (st?.connected) return { state: "ok", text: "Connected" };
  if (st?.enabled && !st.pollerRunning) return { state: "err", text: "Poller not running" };
  if (st?.enabled) return { state: "err", text: "Disconnected" };
  return { state: "warn", text: "Disabled" };
}

/* ---- pool decoding ------------------------------------------------------ */

/**
 * Decode a value dlms-poller mirrored into the pool. The DLMS master uses the
 * pool's native typed layout: multi-word values are stored LOW word first
 * (unlike the Modbus master's hi-word-first ABCD mirror).
 * @param {number[]} w  16-bit words starting at the entry's pool address
 * @returns {number|bigint|null}
 */
export function decodeWords(w, dataType) {
  const n = DT[dataType]?.words;
  if (!n || !w || w.length < n) return null;
  const u16 = (i) => w[i] & 0xffff;
  switch (dataType) {
    case "uint16": return u16(0);
    case "int16":  return (u16(0) << 16) >> 16;
    case "uint32": return ((u16(1) << 16) | u16(0)) >>> 0;
    case "int32":  return (u16(1) << 16) | u16(0);
    case "uint64":
    case "int64": {
      let v = 0n;
      for (let i = 3; i >= 0; i--) v = (v << 16n) | BigInt(u16(i));
      return dataType === "int64" ? BigInt.asIntN(64, v) : v;
    }
    case "float32": {
      const dv = new DataView(new ArrayBuffer(4));
      dv.setUint16(0, u16(1)); dv.setUint16(2, u16(0));
      return dv.getFloat32(0);
    }
    case "float64": {
      const dv = new DataView(new ArrayBuffer(8));
      for (let i = 0; i < 4; i++) dv.setUint16(i * 2, u16(3 - i));
      return dv.getFloat64(0);
    }
    default: return null;
  }
}
