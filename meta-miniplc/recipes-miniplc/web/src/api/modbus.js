/*
 * api/modbus.js --- Modbus master config (poll list) + live status.
 *
 * Backed by the firmware REST server (plc-firmware):
 *   GET  /api/config/modbus/master         -> { connection:{...}, reads:[...] }
 *   POST /api/config/modbus/master         (same shape) -> 204, restarts modbus-poller
 *   GET  /api/config/modbus/master/status  -> { connected, enabled, pollerRunning,
 *                                               errorCount, successCount,
 *                                               lastUpdateSec }
 *
 * The master is its own process (modbus-poller); it and the REST server
 * (firmware) share state through the register pool, so `status` is live even
 * though a different process owns the socket.
 *
 * Config document shape:
 *   connection: { enabled:bool, deviceName:str (first part of its tags), ip:str, port:int, pollMs:int }
 *   reads[]:    { id, name, enabled, unitId, fn, address, dataType,
 *                 quantity, wordOrder, bit, length, enum, multiplier,
 *                 poolAddress }
 *   fn         ∈ coil | discrete | input | holding
 *   dataType   ∈ bool | uint16 | int16 | uint32 | int32 | uint64 | int64 |
 *                float32 | float64 | string
 *   wordOrder  ∈ ABCD | DCBA | CDAB | BADC
 *   bit        0-15 (bool on a register table)
 *   length     string length in chars (string only)
 *   enum       "0:Off;1:Run;2:Fault" (display-only metadata)
 *
 * getMasterConfig()/getMasterStatus() fall back to a demo payload when the
 * endpoint is unreachable, tagging the result with `source: "live" | "demo"`
 * so the UI can badge it honestly (mirrors api/regs.js).
 */

import { api } from "./client.js";

const CFG_PATH    = "/config/modbus/master";
const STATUS_PATH = "/config/modbus/master/status";

const DEMO_CONFIG = {
  connection: {
    enabled: false,
    transport: "tcp",
    ip: "192.168.1.50",
    port: 502,
    serialPort: "/dev/ttyUSB0",
    baud: 9600,
    parity: "N",
    dataBits: 8,
    stopBits: 1,
    pollMs: 1000,
  },
  reads: [],
};

const DEMO_STATUS = {
  connected: false,
  enabled: false,
  errorCount: 0,
  successCount: 0,
  lastUpdateSec: 0,
};

/* ---- normalization ------------------------------------------------------ */

let _rid = 0;
const nextRid = () => `e${Date.now().toString(36)}${(++_rid).toString(36)}`;

/* Migrate legacy configs: missing transport -> "tcp". */
function normTransport(t) {
  const s = String(t ?? "tcp");
  return s === "rtu" ? "rtu" : "tcp";
}

function normConn(c) {
  c = c || {};
  return {
    enabled:    !!c.enabled,
    deviceName: String(c.deviceName ?? "modbus1"),
    transport:  normTransport(c.transport),
    ip:         String(c.ip ?? ""),
    port:       Number(c.port ?? 502),
    serialPort: String(c.serialPort ?? "/dev/ttyUSB0"),
    baud:       Number(c.baud ?? 9600),
    parity:     ["N", "E", "O"].includes(String(c.parity)) ? String(c.parity) : "N",
    dataBits:   Number(c.dataBits ?? 8),
    stopBits:   Number(c.stopBits ?? 1),
    pollMs:     Number(c.pollMs ?? 1000),
  };
}

/* Migrate legacy values so configs written by the old schema still load. */
function normDataType(dt) {
  const s = String(dt ?? "uint16");
  return s === "bit" ? "bool" : s;
}
function normWordOrder(wo) {
  const s = String(wo ?? "ABCD");
  if (s === "hi") return "ABCD";
  if (s === "lo") return "CDAB";
  return ["ABCD", "DCBA", "CDAB", "BADC"].includes(s) ? s : "ABCD";
}

function normRead(r) {
  r = r || {};
  return {
    // The firmware doesn't persist an id; keep the client's if present, else
    // mint a stable one for React keys / row editing.
    id:          r.id != null ? String(r.id) : nextRid(),
    name:        String(r.name ?? ""),
    enabled:     r.enabled == null ? true : !!r.enabled,
    unitId:      Number(r.unitId ?? 1),
    fn:          String(r.fn ?? "holding"),
    address:     Number(r.address ?? 0),
    dataType:    normDataType(r.dataType),
    quantity:    Number(r.quantity ?? 1),
    wordOrder:   normWordOrder(r.wordOrder),
    bit:         Number(r.bit ?? 0),
    length:      Number(r.length ?? 8),
    enumStr:     String(r.enum ?? ""),
    multiplier:  Number(r.multiplier ?? 1),
    poolAddress: Number(r.poolAddress ?? 6000),
  };
}

function normConfig(d) {
  return {
    connection: normConn(d?.connection),
    reads: Array.isArray(d?.reads) ? d.reads.map(normRead) : [],
  };
}

/* Serialize the UI config into the wire shape the firmware validates. The `id`
 * is UI-only, so it's dropped from each read entry. */
function toWire(config) {
  const c = config.connection || {};
  return {
    connection: {
      enabled:    !!c.enabled,
      deviceName: String(c.deviceName ?? "").trim(),
      transport:  normTransport(c.transport),
      ip:         String(c.ip ?? "").trim(),
      port:       Number(c.port),
      serialPort: String(c.serialPort ?? "").trim(),
      baud:       Number(c.baud),
      parity:     ["N", "E", "O"].includes(String(c.parity)) ? String(c.parity) : "N",
      dataBits:   Number(c.dataBits),
      stopBits:   Number(c.stopBits),
      pollMs:     Number(c.pollMs),
    },
    reads: (config.reads || []).map((r) => ({
      name:        String(r.name ?? "").trim(),
      enabled:     !!r.enabled,
      unitId:      Number(r.unitId),
      fn:          String(r.fn),
      address:     Number(r.address),
      dataType:    normDataType(r.dataType),
      quantity:    Number(r.quantity),
      wordOrder:   normWordOrder(r.wordOrder),
      bit:         Number(r.bit) || 0,
      length:      Number(r.length) || 0,
      enum:        String(r.enumStr ?? "").trim(),
      multiplier:  Number(r.multiplier),
      poolAddress: Number(r.poolAddress),
    })),
  };
}

/* ---- public API --------------------------------------------------------- */

/**
 * @returns {Promise<{config:object, source:"live"|"demo"}>}
 */
export async function getMasterConfig() {
  try {
    const d = await api.get(CFG_PATH);
    if (d && typeof d === "object") return { config: normConfig(d), source: "live" };
    throw new Error("unexpected master config payload");
  } catch {
    return { config: normConfig(DEMO_CONFIG), source: "demo" };
  }
}

/**
 * Persist the master config. Firmware validates, writes the file and restarts
 * the poller, so the new config takes effect within a couple of seconds. Returns
 * nothing on success; throws ApiError on a non-2xx response (e.g. a validation
 * failure, whose body carries `{ error }`).
 */
export async function saveMasterConfig(config) {
  await api.post(CFG_PATH, toWire(config));
}

/**
 * @returns {Promise<{status:object, source:"live"|"demo"}>}
 */
export async function getMasterStatus() {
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
    throw new Error("unexpected master status payload");
  } catch {
    return { status: { ...DEMO_STATUS }, source: "demo" };
  }
}

/* ---- status badge ------------------------------------------------------- */

/** Same rules as dlmsBadge(): a poller that is not running is never "connected". */
export function modbusBadge(st) {
  if (st?.connected) return { state: "ok", text: "Connected" };
  if (st?.enabled && st.pollerRunning === false) return { state: "err", text: "Poller not running" };
  if (st?.enabled) return { state: "err", text: "Disconnected" };
  return { state: "warn", text: "Disabled" };
}
