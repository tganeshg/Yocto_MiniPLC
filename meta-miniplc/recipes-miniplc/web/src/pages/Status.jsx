/*
 * Status --- live status roll-up for *configured* protocols.
 *
 * Per the nav architecture (navModel.js): Configuration = what you set up,
 * Status = what's happening live. This page lists one section per configured
 * protocol: Modbus Master and DLMS / COSEM Master are wired; the section
 * framework is generic so MQTT / PLC / OPC UA can drop in the same way later.
 * A protocol's tab (and its rows in the pool usage map) only appears once it
 * has been configured --- see isModbusConfigured() / isDlmsConfigured().
 *
 * The Modbus section shows a health card (connection + poll counters) plus a
 * live-values table: every poll entry decoded from the shared register pool.
 *
 * LIVE: the master config comes from getMasterConfig(); poll counters from
 * usePoll(getMasterStatus); pool register values from getRegs() over the span
 * covering every read entry. Each entry is decoded from its canonical ABCD
 * pool words (the HMI already applied wordOrder at poll time). The API layer
 * falls back to demo data when the device is unreachable and reports it via a
 * `source` flag, which we surface as a badge.
 */

import { useEffect, useState } from "react";
import { getMasterConfig, getMasterStatus } from "../api/modbus.js";
import { getDlmsConfig, getDlmsStatus, DT as DLMS_DT, decodeWords } from "../api/dlms.js";
import { getRegs } from "../api/regs.js";
import { isModbusConfigured, isDlmsConfigured } from "../domain/protocols.js";
import { usePoll } from "../hooks/usePoll.js";

// ---- pool register classes (mirrors mdcu_regmap.h) ------------------------
const POOL_CLASSES = [
  { id: "S", label: "System",   base: 0,    len: 5000,  color: "primary",
    hint: "firmware / HMI status telemetry" },
  { id: "I", label: "Local I/O", base: 5000, len: 1000,  color: "info",
    hint: "GPIO digital + analog" },
  { id: "R", label: "General",  base: 6000, len: 44000, color: "success",
    hint: "shared --- any protocol maps here" },
];
// Which class a pool address belongs to.
function poolClass(addr) {
  const a = Number(addr);
  for (const c of POOL_CLASSES) if (a >= c.base && a < c.base + c.len) return c;
  return { id: "?", label: "?", color: "secondary" };
}

// ---- type metadata (mirrors Modbus.jsx) ----------------------------------
const DT = {
  bool:    { label: "Boolean",     regs: 1, bool: true },
  uint16:  { label: "Unsigned 16", regs: 1, int: true },
  int16:   { label: "Signed 16",   regs: 1, int: true },
  uint32:  { label: "Unsigned 32", regs: 2, int: true },
  int32:   { label: "Signed 32",   regs: 2, int: true },
  uint64:  { label: "Unsigned 64", regs: 4, int: true },
  int64:   { label: "Signed 64",   regs: 4, int: true },
  float32: { label: "Float 32",    regs: 2, float: true },
  float64: { label: "Float 64",    regs: 4, float: true },
  string:  { label: "String",      regs: 0, str: true },
};
const FN = {
  coil:     { label: "Coil",             fc: "FC01" },
  discrete: { label: "Discrete Input",   fc: "FC02" },
  input:    { label: "Input Register",   fc: "FC04" },
  holding:  { label: "Holding Register", fc: "FC03" },
};

// Pool words consumed by an entry (one pool word per source register; a bool is
// one word after bit-extraction; a string is ceil(chars/2) words).
function entryWords(e) {
  if (DT[e.dataType]?.str) return Math.ceil((Number(e.length) || 0) / 2);
  if (DT[e.dataType]?.bool) return Number(e.quantity) || 1;
  return (Number(e.quantity) || 1) * (DT[e.dataType]?.regs ?? 1);
}

// ---- decode ---------------------------------------------------------------
// The pool stores canonical ABCD (big-endian, hi-word/hi-byte first): the HMI
// already applied wordOrder at poll time. So display decode is plain
// big-endian --- no wordOrder needed here.
function wordsToView(words) {
  const buf = new ArrayBuffer(words.length * 2);
  const dv = new DataView(buf);
  words.forEach((w, i) => dv.setUint16(i * 2, w & 0xffff, false)); // big-endian
  return dv;
}

function decodeScalar(dtId, words) {
  const dv = wordsToView(words);
  switch (dtId) {
    case "bool":    return words[0] !== 0;
    case "uint16":  return dv.getUint16(0, false);
    case "int16":   return dv.getInt16(0, false);
    case "uint32":  return dv.getUint32(0, false);
    case "int32":   return dv.getInt32(0, false);
    case "uint64":  return dv.getBigUint64(0, false);
    case "int64":   return dv.getBigInt64(0, false);
    case "float32": return dv.getFloat32(0, false);
    case "float64": return dv.getFloat64(0, false);
    default:        return null;
  }
}

function decodeString(words, len) {
  let s = "";
  for (const w of words) {
    s += String.fromCharCode((w >> 8) & 0xff);
    s += String.fromCharCode(w & 0xff);
  }
  if (len) s = s.slice(0, len);
  return s.replace(/\0+$/, "").replace(/\s+$/, "");
}

function parseEnum(str) {
  const map = {};
  String(str || "").split(";").forEach((pair) => {
    const [k, ...rest] = pair.split(":");
    if (k !== "" && rest.length) map[Number(k)] = rest.join(":");
  });
  return map;
}

// Decode a whole entry from its canonical pool words into a display string.
function decodeEntry(entry, words) {
  const dt = DT[entry.dataType];
  if (!dt) return { text: "\u2014", raw: words };

  if (dt.str) {
    return { text: JSON.stringify(decodeString(words, Number(entry.length))), raw: words };
  }

  const per = dt.regs || 1;
  const count = dt.bool ? (Number(entry.quantity) || 1) : (Number(entry.quantity) || 1);
  const enumMap = parseEnum(entry.enum);
  const mult = Number(entry.multiplier) || 1;

  const fmtOne = (slice) => {
    let v = decodeScalar(entry.dataType, slice);
    if (dt.bool) {
      const on = !!v;
      if (enumMap[on ? 1 : 0] !== undefined) return enumMap[on ? 1 : 0];
      return on ? "ON" : "OFF";
    }
    // numeric
    if (typeof v === "bigint") {
      // enum lookup on 64-bit is unusual; apply only if the value fits
      const asNum = Number(v);
      if (enumMap[asNum] !== undefined) return `${v} (${enumMap[asNum]})`;
      return mult !== 1 ? `${v} \u00d7${mult}` : v.toString();
    }
    if (dt.int) {
      if (enumMap[v] !== undefined) return `${v} (${enumMap[v]})`;
      const scaled = v * mult;
      return mult !== 1 ? String(round(scaled)) : String(v);
    }
    // float
    const scaled = v * mult;
    return String(round(scaled));
  };

  if (dt.bool && count === 1) return { text: fmtOne([words[0]]), raw: words };

  const parts = [];
  const step = dt.bool ? 1 : per;
  for (let i = 0; i < count; i++) {
    parts.push(fmtOne(words.slice(i * step, i * step + step)));
  }
  return { text: parts.length === 1 ? parts[0] : `[${parts.join(", ")}]`, raw: words };
}

function round(n) {
  if (!Number.isFinite(n)) return n;
  const r = Math.round(n * 1e6) / 1e6;
  return Object.is(r, -0) ? 0 : r;
}

// ---- presentational helpers ----------------------------------------------
function StatusBadge({ state, text }) {
  const map = { ok: "success", warn: "warning", err: "danger" };
  return <span className={`badge text-bg-${map[state] || "secondary"}`}>{text}</span>;
}

// Age of a device timestamp. `nowSec` should be the *device's* current epoch
// (sys.epoch) so the result is correct even when the device RTC is unset and
// disagrees with the browser clock. Falls back to the browser clock only if no
// device clock is available (e.g. demo mode).
function relTime(epochSec, nowSec) {
  if (!epochSec) return "never";
  const now = Number.isFinite(nowSec) && nowSec > 0 ? nowSec : Math.floor(Date.now() / 1000);
  const diff = now - epochSec;
  if (diff < 0) return "just now";
  if (diff < 60) return `${diff}s ago`;
  if (diff < 3600) return `${Math.floor(diff / 60)}m ago`;
  return `${Math.floor(diff / 3600)}h ago`;
}

// Decode the device's current epoch from SYS reg 4..5 (u32, low word first ---
// see mdcu_regmap.h). Returns null when unavailable.
function sysEpochSec(regs) {
  if (!regs || !Array.isArray(regs.values) || regs.values.length < 2) return null;
  const lo = regs.values[0] & 0xffff;
  const hi = regs.values[1] & 0xffff;
  const sec = hi * 65536 + lo;
  return sec > 0 ? sec : null;
}

// ---- live pool-read helpers ----------------------------------------------
// The smallest [start, count] pool window that covers every read entry, so we
// can fetch all their values in one getRegs() call. Returns null if no reads.
function poolSpan(reads) {
  let lo = Infinity, hi = -Infinity;
  for (const r of reads) {
    const w = entryWords(r);
    if (w <= 0) continue;
    const s = Number(r.poolAddress);
    lo = Math.min(lo, s);
    hi = Math.max(hi, s + w - 1);
  }
  if (!Number.isFinite(lo)) return null;
  return { start: lo, count: hi - lo + 1 };
}

// Slice one entry's canonical words out of a fetched pool window.
function entryWordsFromPool(read, regs) {
  if (!regs || !Array.isArray(regs.values)) return [];
  const w = entryWords(read);
  const off = Number(read.poolAddress) - regs.start;
  if (off < 0 || off + w > regs.values.length) return [];
  return regs.values.slice(off, off + w);
}

// DLMS reads store 1/2/4 pool words by dataType (low word first).
const dlmsWords = (r) => DLMS_DT[r.dataType]?.words ?? 0;
function dlmsSpan(reads) {
  let lo = Infinity, hi = -Infinity;
  for (const r of reads) {
    const w = dlmsWords(r);
    if (w <= 0 || !r.enabled) continue;
    lo = Math.min(lo, Number(r.poolAddress));
    hi = Math.max(hi, Number(r.poolAddress) + w - 1);
  }
  if (!Number.isFinite(lo) || hi - lo + 1 > 500) return null;
  return { start: lo, count: hi - lo + 1 };
}

// ---- Modbus master section -----------------------------------------------
function ModbusMasterSection({ conn, status, reads, deviceEpoch }) {
  let badge = { state: "warn", text: "Disabled" };
  if (status.connected) badge = { state: "ok", text: "Connected" };
  else if (status.enabled) badge = { state: "err", text: "Disconnected" };

  const total = (status.successCount ?? 0) + (status.errorCount ?? 0);
  const rate = total > 0 ? ((status.successCount / total) * 100).toFixed(1) + "%" : "\u2014";
  const link = conn.transport === "rtu"
    ? `${conn.serialPort} @ ${conn.baud} ${conn.parity}${conn.dataBits}${conn.stopBits}`
    : `${conn.ip}:${conn.port}`;

  return (
    <div className="mdcu-card mt-3">
      <div className="d-flex align-items-center justify-content-between mb-3">
        <div className="d-flex align-items-center gap-2">
          <i className="bi bi-hdd-network" />
          <div className="mdcu-stat-label mb-0">Modbus Master</div>
          <span className="badge text-bg-secondary">{conn.transport === "rtu" ? "RTU" : "TCP"}</span>
        </div>
        <div className="d-flex align-items-center gap-2">
          <StatusBadge state={badge.state} text={badge.text} />
          <span className="text-secondary small font-monospace">{link}</span>
        </div>
      </div>

      {/* health strip */}
      <div className="row g-2 mb-3">
        {[
          ["Successful", status.successCount ?? "\u2014"],
          ["Failed", status.errorCount ?? "\u2014"],
          ["Success rate", rate],
          ["Last poll", relTime(status.lastUpdateSec, deviceEpoch)],
        ].map(([k, v]) => (
          <div className="col-6 col-md-3" key={k}>
            <div className="border rounded p-2 h-100">
              <div className="text-secondary small">{k}</div>
              <div className="fw-semibold">{v}</div>
            </div>
          </div>
        ))}
      </div>

      {/* live values */}
      <div className="table-responsive">
        <table className="table table-sm align-middle mb-0">
          <thead>
            <tr className="text-secondary small">
              <th>Name</th><th>Function</th><th className="text-end">Address</th>
              <th>Type</th><th>Value</th><th className="text-end">Pool</th>
            </tr>
          </thead>
          <tbody>
            {reads.map((r) => {
              const need = entryWords(r);
              const words = (r.words || []).slice(0, need);
              const ready = need > 0 && words.length === need;
              const dec = ready ? decodeEntry(r, words) : { text: "\u2014", raw: words };
              const dt = DT[r.dataType];
              const poolCell = need > 1
                ? `${r.poolAddress}\u2013${r.poolAddress + need - 1}` : `${r.poolAddress}`;
              return (
                <tr key={r.name}>
                  <td className="fw-semibold">{r.name}</td>
                  <td className="small">{FN[r.fn]?.label} <span className="text-secondary">{FN[r.fn]?.fc}</span></td>
                  <td className="text-end font-monospace small">{r.address}</td>
                  <td className="small">
                    {dt?.label}
                    {dt?.bool && r.bit != null && <span className="text-secondary"> ·bit {r.bit}</span>}
                    {dt?.str && <span className="text-secondary"> ·{r.length}c</span>}
                    {!dt?.bool && !dt?.str && dt?.regs > 1 && <span className="text-secondary"> ·{r.wordOrder}</span>}
                  </td>
                  <td className="font-monospace fw-semibold" title={`raw: [${words.join(", ")}]`}>{dec.text}</td>
                  <td className="text-end font-monospace small">{poolCell}</td>
                </tr>
              );
            })}
            {reads.length === 0 && (
              <tr><td colSpan={6} className="text-center text-secondary small py-3">No read entries configured.</td></tr>
            )}
          </tbody>
        </table>
      </div>
    </div>
  );
}

// ---- DLMS / COSEM master section ------------------------------------------
function DlmsMasterSection({ conn, status, reads, regs, deviceEpoch }) {
  let badge = { state: "warn", text: "Disabled" };
  if (status.connected) badge = { state: "ok", text: "Connected" };
  else if (status.enabled) badge = { state: "err", text: "Disconnected" };

  const total = (status.successCount ?? 0) + (status.errorCount ?? 0);
  const rate = total > 0 ? ((status.successCount / total) * 100).toFixed(1) + "%" : "\u2014";
  const fmt = (n) => (n == null ? "\u2014"
    : Number(n).toLocaleString(undefined, { maximumFractionDigits: 6 }));

  return (
    <div className="mdcu-card mt-3">
      <div className="d-flex align-items-center justify-content-between mb-3">
        <div className="d-flex align-items-center gap-2">
          <i className="bi bi-lightning-charge" />
          <div className="mdcu-stat-label mb-0">DLMS / COSEM Master</div>
          <span className="badge text-bg-secondary">TCP</span>
        </div>
        <div className="d-flex align-items-center gap-2">
          <StatusBadge state={badge.state} text={badge.text} />
          <span className="text-secondary small font-monospace">
            {conn.ip}:{conn.port} · client {conn.clientAddress} / server {conn.serverAddress}
          </span>
        </div>
      </div>

      <div className="row g-2 mb-3">
        {[
          ["Successful", status.successCount ?? "\u2014"],
          ["Failed", status.errorCount ?? "\u2014"],
          ["Success rate", rate],
          ["Last poll", relTime(status.lastUpdateSec, deviceEpoch)],
        ].map(([k, v]) => (
          <div className="col-6 col-md-3" key={k}>
            <div className="border rounded p-2 h-100">
              <div className="text-secondary small">{k}</div>
              <div className="fw-semibold">{v}</div>
            </div>
          </div>
        ))}
      </div>

      <div className="table-responsive">
        <table className="table table-sm align-middle mb-0">
          <thead>
            <tr className="text-secondary small">
              <th>Name</th><th>OBIS</th><th>Type</th>
              <th className="text-end">Raw</th><th className="text-end">Value</th>
              <th className="text-end">Pool</th>
            </tr>
          </thead>
          <tbody>
            {reads.map((r) => {
              const w = dlmsWords(r);
              const off = Number(r.poolAddress) - (regs?.start ?? 0);
              const have = regs && r.enabled && w > 0 && off >= 0 && off + w <= regs.values.length;
              const raw = have ? decodeWords(regs.values.slice(off, off + w), r.dataType) : null;
              const poolCell = w > 1 ? `${r.poolAddress}\u2013${r.poolAddress + w - 1}` : `${r.poolAddress}`;
              return (
                <tr key={r.id} className={r.enabled ? "" : "opacity-50"}>
                  <td className="fw-semibold">{r.name || <span className="text-secondary fst-italic">unnamed</span>}</td>
                  <td className="font-monospace small">{r.obis}</td>
                  <td className="small">{DLMS_DT[r.dataType]?.label}</td>
                  <td className="text-end font-monospace small text-secondary">{raw == null ? "\u2014" : fmt(raw)}</td>
                  <td className="text-end fw-semibold">
                    {raw == null ? "\u2014" : <>{fmt(Number(raw) * r.multiplier)} <span className="text-secondary fw-normal small">{r.unit}</span></>}
                  </td>
                  <td className="text-end font-monospace small">{poolCell}</td>
                </tr>
              );
            })}
            {reads.length === 0 && (
              <tr><td colSpan={6} className="text-center text-secondary small py-3">No readings configured.</td></tr>
            )}
          </tbody>
        </table>
      </div>
    </div>
  );
}

// ---- pool register usage --------------------------------------------------
// System (S) telemetry the firmware/HMI always publishes. Static: these slots
// are owned by the platform, not user-configurable.
const SYS_USAGE = [
  { start: 0,  end: 1,  who: "System", purpose: "CPU temperature" },
  { start: 2,  end: 3,  who: "System", purpose: "Uptime" },
  { start: 4,  end: 5,  who: "System", purpose: "Wall-clock epoch (UTC)" },
  { start: 6,  end: 6,  who: "System", purpose: "Heartbeat" },
];
// Protocol status slots are listed only while that protocol is configured.
const MODBUS_STATUS_USAGE = { start: 7,  end: 13, who: "System", purpose: "Modbus master status" };
const DLMS_STATUS_USAGE   = { start: 14, end: 37, who: "System", purpose: "DLMS master status + meter id" };

// Build the "who uses which registers" rows from every producer we know about.
// Only *used* spans appear --- unused pool registers are omitted by design.
function poolUsage(reads, dlmsReads, modbusOn, dlmsOn) {
  const rows = [...SYS_USAGE];
  if (modbusOn) rows.push(MODBUS_STATUS_USAGE);
  if (dlmsOn) rows.push(DLMS_STATUS_USAGE);
  for (const r of dlmsOn ? dlmsReads : []) {
    const w = dlmsWords(r);
    if (w <= 0) continue;
    rows.push({
      start: Number(r.poolAddress),
      end: Number(r.poolAddress) + w - 1,
      who: "DLMS Master",
      purpose: (r.name || r.obis || "unnamed") + (r.enabled ? "" : " (disabled)"),
    });
  }
  for (const r of modbusOn ? reads : []) {
    const w = entryWords(r);
    if (w <= 0) continue;
    rows.push({
      start: Number(r.poolAddress),
      end: Number(r.poolAddress) + w - 1,
      who: "Modbus Master",
      purpose: r.name || "unnamed",
    });
  }
  return rows.sort((a, b) => a.start - b.start);
}

// ---- pool register section (usage map, not values) ------------------------
function PoolRegisterSection({ reads, dlmsReads, modbusOn, dlmsOn }) {
  const rows = poolUsage(reads, dlmsReads, modbusOn, dlmsOn);
  return (
    <div className="mdcu-card mt-3">
      <div className="d-flex align-items-center gap-2 mb-3">
        <i className="bi bi-table" />
        <div className="mdcu-stat-label mb-0">Pool Register Usage</div>
      </div>

      {/* class legend --- reflects the S / I / R categorisation */}
      <div className="d-flex flex-wrap gap-3 mb-3 small">
        {POOL_CLASSES.map((c) => (
          <span key={c.id} className="d-flex align-items-center gap-1">
            <span className={`badge text-bg-${c.color}`}>{c.id}</span>
            <span className="fw-semibold">{c.label}</span>
            <span className="text-secondary font-monospace">
              {`${c.base}\u2013${c.base + c.len - 1}`}
            </span>
            <span className="text-secondary">· {c.hint}</span>
          </span>
        ))}
      </div>

      <div className="table-responsive">
        <table className="table table-sm align-middle mb-0">
          <thead>
            <tr className="text-secondary small">
              <th className="text-end">Registers</th><th>Class</th>
              <th>Used by</th><th>Purpose</th>
            </tr>
          </thead>
          <tbody>
            {rows.map((row, i) => {
              const cls = poolClass(row.start);
              const range = row.end > row.start ? `${row.start}\u2013${row.end}` : `${row.start}`;
              return (
                <tr key={`${row.start}-${i}`}>
                  <td className="text-end font-monospace">{range}</td>
                  <td><span className={`badge text-bg-${cls.color}`}>{cls.id}</span></td>
                  <td className="fw-semibold">{row.who}</td>
                  <td className="small text-secondary">{row.purpose}</td>
                </tr>
              );
            })}
            {rows.length === 0 && (
              <tr><td colSpan={4} className="text-center text-secondary small py-3">No pool registers in use.</td></tr>
            )}
          </tbody>
        </table>
      </div>
      <div className="text-secondary small mt-2">
        Only registers currently in use are listed. Unused registers are free for any protocol.
      </div>
    </div>
  );
}

// ---- page -----------------------------------------------------------------
const EMPTY_STATUS = { connected: false, enabled: false, successCount: 0, errorCount: 0, lastUpdateSec: 0 };

export default function Status() {
  const [tab, setTab] = useState("pool");

  // Master config: loaded once on mount (rarely changes; edits happen on the
  // Configuration page, which restarts the HMI anyway).
  const [cfg, setCfg] = useState(null); // { connection, reads, source } | null
  useEffect(() => {
    let alive = true;
    getMasterConfig().then(({ config, source }) => {
      if (alive) setCfg({ ...config, source });
    });
    return () => { alive = false; };
  }, []);

  const [dcfg, setDcfg] = useState(null); // DLMS: { connection, reads, source } | null
  useEffect(() => {
    let alive = true;
    getDlmsConfig().then(({ config, source }) => {
      if (alive) setDcfg({ ...config, source });
    });
    return () => { alive = false; };
  }, []);

  const modbusOn = isModbusConfigured(cfg);
  const dlmsOn = isDlmsConfigured(dcfg);

  const reads = cfg?.reads ?? [];
  const conn = cfg?.connection ?? null;
  const dreads = dcfg?.reads ?? [];
  const dconn = dcfg?.connection ?? null;

  // Poll counters (every 2s) and the pool window covering all reads (every 1s).
  // Protocols that aren't configured are not polled at all.
  const statusPoll = usePoll(() => (modbusOn ? getMasterStatus() : Promise.resolve(null)), 2000, [modbusOn]);
  const span = modbusOn ? poolSpan(reads) : null;
  const regsPoll = usePoll(
    () => (span ? getRegs(span.start, span.count) : Promise.resolve(null)),
    1000,
    [span?.start, span?.count]
  );
  const dStatusPoll = usePoll(() => (dlmsOn ? getDlmsStatus() : Promise.resolve(null)), 2000, [dlmsOn]);
  const dspan = dlmsOn ? dlmsSpan(dreads) : null;
  const dRegsPoll = usePoll(
    () => (dspan ? getRegs(dspan.start, dspan.count) : Promise.resolve(null)),
    1000,
    [dspan?.start, dspan?.count]
  );

  // Device wall-clock (sys.epoch, reg 4..5) --- the reference for "last poll"
  // freshness, so it's correct even when the device RTC disagrees with the PC.
  const sysPoll = usePoll(() => getRegs(4, 2), 2000);
  const deviceEpoch = sysEpochSec(sysPoll.data);

  const status = statusPoll.data?.status ?? EMPTY_STATUS;
  const regs = regsPoll.data ?? null;
  const dStatus = dStatusPoll.data?.status ?? EMPTY_STATUS;
  const dRegs = dRegsPoll.data ?? null;

  // Attach each entry's live pool words so ModbusMasterSection can decode them.
  const readsWithWords = reads.map((r) => ({ ...r, words: entryWordsFromPool(r, regs) }));

  // Honest source badge: live only when every feeding source is live.
  const sources = [
    cfg?.source, dcfg?.source,
    modbusOn && statusPoll.data?.source, modbusOn && regsPoll.data?.source,
    dlmsOn && dStatusPoll.data?.source, dlmsOn && dRegsPoll.data?.source,
  ].filter(Boolean);
  const live = sources.length > 0 && sources.every((s) => s === "live");
  const badge = (cfg == null || dcfg == null) ? { text: "loading", cls: "secondary" }
              : live ? { text: "live", cls: "success" }
              : { text: "demo", cls: "secondary" };

  // Sub-sections: Pool Registers first, then one per configured protocol.
  const tabs = [
    { id: "pool", label: "Pool Registers", icon: "bi-table" },
    ...(modbusOn ? [{ id: "modbus", label: "Modbus Master", icon: "bi-hdd-network" }] : []),
    ...(dlmsOn ? [{ id: "dlms", label: "DLMS / COSEM Master", icon: "bi-lightning-charge" }] : []),
  ];
  // A tab can disappear (config loads late / protocol removed): fall back to Pool.
  const activeTab = tabs.some((t) => t.id === tab) ? tab : "pool";

  return (
    <>
      <div className="d-flex align-items-center justify-content-between">
        <div>
          <h5 className="mb-1">Live Status</h5>
          <div className="text-secondary small">Pool register map and live status of configured protocols.</div>
        </div>
        <span className={`badge text-bg-${badge.cls}`}>{badge.text}</span>
      </div>

      <ul className="nav nav-tabs mt-3">
        {tabs.map((t) => (
          <li className="nav-item" key={t.id}>
            <button
              type="button"
              className={`nav-link ${activeTab === t.id ? "active" : ""}`}
              onClick={() => setTab(t.id)}
            >
              <i className={`bi ${t.icon} me-1`} />{t.label}
            </button>
          </li>
        ))}
      </ul>

      {activeTab === "pool" && (
        <PoolRegisterSection reads={reads} dlmsReads={dreads} modbusOn={modbusOn} dlmsOn={dlmsOn} />
      )}
      {activeTab === "dlms" && (
        dconn
          ? <DlmsMasterSection conn={dconn} status={dStatus} reads={dreads} regs={dRegs} deviceEpoch={deviceEpoch} />
          : <div className="mdcu-card mt-3 text-secondary small">Loading DLMS configuration…</div>
      )}
      {activeTab === "modbus" && (
        conn
          ? <ModbusMasterSection conn={conn} status={status} reads={readsWithWords} deviceEpoch={deviceEpoch} />
          : <div className="mdcu-card mt-3 text-secondary small">Loading master configuration…</div>
      )}
    </>
  );
}
