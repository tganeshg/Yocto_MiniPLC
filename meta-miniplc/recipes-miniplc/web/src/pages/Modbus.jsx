import { useEffect, useState } from "react";
import { getMasterConfig, saveMasterConfig, getMasterStatus, modbusBadge } from "../api/modbus.js";
import { usePoll } from "../hooks/usePoll.js";
import { deviceNameOk, slug } from "../domain/tags.js";

/*
 * Modbus --- protocol configuration page with two roles:
 *
 *   Master  the device polls external field devices (client).  LIVE: wired to
 *           the firmware REST server (GET/POST /api/config/modbus/master and
 *           .../status). The master is the modbus-poller process; status is read
 *           back through the shared register pool.
 *   Slave   the device serves its register pool to a SCADA master (server).
 *           Still a design PREVIEW --- no firmware backing yet (Slice D).
 */

// The Modbus master drives a single slave connection over either Modbus TCP or
// Modbus RTU (serial). It holds a
// POLL TABLE: a list of read entries, each with its own function, address,
// data type, quantity and multiplier, mapped to a chosen destination in the
// register pool. Raw register words are stored in the pool; the multiplier is
// metadata that consumers apply when displaying the value.
//
// The connection + poll table are LIVE: loaded from and saved to the firmware
// REST server (GET/POST /api/config/modbus/master). Saving restarts
// modbus-poller so that it loads the new settings.

// ---- Modbus domain vocabulary --------------------------------------------
const FUNCTIONS = [
  { id: "coil",     label: "Coil",             fc: "FC01", bits: true  },
  { id: "discrete", label: "Discrete Input",   fc: "FC02", bits: true  },
  { id: "input",    label: "Input Register",   fc: "FC04", bits: false },
  { id: "holding",  label: "Holding Register", fc: "FC03", bits: false },
];
const FN = Object.fromEntries(FUNCTIONS.map((f) => [f.id, f]));

const DATA_TYPES = [
  { id: "bool",    label: "Boolean",       regs: 1, bool: true,  int: true  },
  { id: "uint16",  label: "Unsigned 16",   regs: 1, int: true  },
  { id: "int16",   label: "Signed 16",     regs: 1, int: true  },
  { id: "uint32",  label: "Unsigned 32",   regs: 2, int: true  },
  { id: "int32",   label: "Signed 32",     regs: 2, int: true  },
  { id: "uint64",  label: "Unsigned 64",   regs: 4, int: true  },
  { id: "int64",   label: "Signed 64",     regs: 4, int: true  },
  { id: "float32", label: "Float 32",      regs: 2 },
  { id: "float64", label: "Float 64",      regs: 4 },
  { id: "string",  label: "String",        regs: 0, str: true  },
];
const DT = Object.fromEntries(DATA_TYPES.map((d) => [d.id, d]));

const WORD_ORDERS = [
  { id: "ABCD", label: "ABCD — big-endian" },
  { id: "CDAB", label: "CDAB — word-swapped" },
  { id: "BADC", label: "BADC — byte-swapped" },
  { id: "DCBA", label: "DCBA — little-endian" },
];

// Data types allowed for a given function: coil/discrete tables carry only a
// boolean; register tables can carry any type (bool = extract one bit).
function typesForFn(fnId) {
  return FN[fnId]?.bits ? DATA_TYPES.filter((d) => d.bool) : DATA_TYPES;
}
const isBool  = (dtId) => !!DT[dtId]?.bool;
const isStr   = (dtId) => !!DT[dtId]?.str;
const isInt   = (dtId) => !!DT[dtId]?.int;
// Word order matters for any multi-byte numeric (incl. 16-bit byte swap); it is
// meaningless for a single boolean.
const showWordOrder = (dtId) => !isBool(dtId) && !isStr(dtId);

// ---- ids for new rows (client-side only; firmware doesn't persist ids) ----
let _rowId = 0;
const nid = () => `n${Date.now().toString(36)}${(++_rowId).toString(36)}`;

// Pool words consumed by a read entry (one pool word per source register; a
// bool is one word; a string is ceil(chars/2) words).
// Protocol pollers map into the R (general/shared) class: [6000, 49999].
const POOL_MIN = 6000;
const POOL_MAX = 49999;
function entryWords(r) {
  if (isStr(r.dataType)) return Math.ceil((Number(r.length) || 0) / 2);
  if (isBool(r.dataType)) return Number(r.quantity) || 0;
  return (Number(r.quantity) || 0) * (DT[r.dataType]?.regs ?? 1);
}

const SLAVE_SEED = {
  enabled: false,
  transport: "tcp",
  listenPort: 502,
  unitId: 1,
  maxClients: 4,
};

const SLAVE_STATUS = { state: "warn", text: "Disabled", clients: 0 };

const SLAVE_MAP = [
  { table: "Holding Registers", range: "40001\u201340100", source: "SYS pool 0\u201399", access: "Read-only" },
  { table: "Input Registers", range: "30001\u201330050", source: "Modbus pool 0\u201349", access: "Read-only" },
  { table: "Coils", range: "00001\u201300016", source: "PLC outputs 0\u201315", access: "Read / Write" },
  { table: "Discrete Inputs", range: "10001\u201310016", source: "PLC inputs 0\u201315", access: "Read-only" },
];

const SLAVE_CLIENTS = []; // no connected masters (disabled)

// ---- small presentational helpers ---------------------------------------
function StatusBadge({ state, text }) {
  const map = { ok: "success", warn: "warning", err: "danger" };
  return <span className={`badge text-bg-${map[state] || "secondary"}`}>{text}</span>;
}

function Field({ label, children, hint }) {
  return (
    <div className="mb-3">
      <label className="form-label small text-secondary mb-1">{label}</label>
      {children}
      {hint && <div className="form-text small">{hint}</div>}
    </div>
  );
}

// ---- Master status card (live, polled) -----------------------------------
function relTime(epochSec) {
  if (!epochSec) return "never";
  const diff = Math.floor(Date.now() / 1000) - epochSec;
  if (diff < 0) return "just now";
  if (diff < 60) return `${diff}s ago`;
  if (diff < 3600) return `${Math.floor(diff / 60)}m ago`;
  return `${Math.floor(diff / 3600)}h ago`;
}

function MasterStatusCard() {
  const { data } = usePoll(getMasterStatus, 2000);
  const st = data?.status;
  const source = data?.source;

  // Derive the badge from connected/enabled.
  const badge = modbusBadge(st);

  const total = (st?.successCount ?? 0) + (st?.errorCount ?? 0);
  const rate = total > 0 ? ((st.successCount / total) * 100).toFixed(1) + "%" : "\u2014";

  return (
    <div className="mdcu-card h-100">
      <div className="d-flex align-items-center justify-content-between">
        <div className="mdcu-stat-label mb-0">Master Status</div>
        {source === "demo" && <span className="badge text-bg-secondary">demo</span>}
      </div>
      <div className="d-flex align-items-center gap-2 my-2">
        <StatusBadge state={badge.state} text={badge.text} />
        <span className="text-secondary small">last poll {relTime(st?.lastUpdateSec)}</span>
      </div>
      <dl className="row row-cols-2 g-2 small mb-0">
        <div className="col d-flex justify-content-between"><dt className="text-secondary fw-normal">Successful reads</dt><dd className="mb-0 fw-semibold">{st?.successCount ?? "\u2014"}</dd></div>
        <div className="col d-flex justify-content-between"><dt className="text-secondary fw-normal">Failed reads</dt><dd className="mb-0 fw-semibold">{st?.errorCount ?? "\u2014"}</dd></div>
        <div className="col d-flex justify-content-between"><dt className="text-secondary fw-normal">Success rate</dt><dd className="mb-0 fw-semibold">{rate}</dd></div>
        <div className="col d-flex justify-content-between"><dt className="text-secondary fw-normal">Enabled</dt><dd className="mb-0 fw-semibold">{st?.enabled ? "Yes" : "No"}</dd></div>
      </dl>
    </div>
  );
}

// ---- poll-entry row editor (controlled modal) ----------------------------
const BLANK_ENTRY = {
  name: "", enabled: true, unitId: 1, fn: "holding", address: 0,
  dataType: "uint16", quantity: 1, wordOrder: "ABCD", bit: 0, length: 8,
  enumStr: "", multiplier: 1, poolAddress: 6000,
};

function EntryEditor({ entry, onSave, onCancel }) {
  const [e, setE] = useState(entry);
  const num = (k, v) => setE((s) => ({ ...s, [k]: v === "" ? "" : Number(v) }));

  const bool  = isBool(e.dataType);
  const str   = isStr(e.dataType);
  const bitFn = FN[e.fn]?.bits;                 // coil / discrete table
  const showBit  = bool && !bitFn;              // bool on a register table
  const showLen  = str;
  const showEnum = isInt(e.dataType) && !str;   // integers + bool
  const showMult = !bool && !str;               // numerics only

  // Keep dataType valid when the function changes (bit tables allow bool only).
  const onFn = (fnId) => {
    const allowed = typesForFn(fnId).map((d) => d.id);
    setE((s) => ({ ...s, fn: fnId, dataType: allowed.includes(s.dataType) ? s.dataType : allowed[0] }));
  };

  const poolWords = entryWords(e);
  const poolEnd = Number(e.poolAddress) + poolWords - 1;

  return (
    <>
      <div className="modal-backdrop fade show" />
      <div className="modal fade show d-block" tabIndex="-1" role="dialog">
        <div className="modal-dialog modal-dialog-centered">
          <div className="modal-content mdcu-modal">
            <div className="modal-header">
              <h6 className="modal-title mb-0">{entry.id ? "Edit Read Entry" : "Add Read Entry"}</h6>
              <button type="button" className="btn-close" onClick={onCancel} />
            </div>
            <div className="modal-body">
              <div className="row g-3">
                <div className="col-8">
                  <Field label="Name">
                    <input className="form-control form-control-sm" value={e.name}
                      onChange={(ev) => setE((s) => ({ ...s, name: ev.target.value }))}
                      placeholder="e.g. Voltage L1" />
                  </Field>
                </div>
                <div className="col-4">
                  <Field label="Unit ID" hint="0–247">
                    <input className="form-control form-control-sm" type="number" min="0" max="247"
                      value={e.unitId} onChange={(ev) => num("unitId", ev.target.value)} />
                  </Field>
                </div>

                <div className="col-6">
                  <Field label="Function">
                    <select className="form-select form-select-sm" value={e.fn}
                      onChange={(ev) => onFn(ev.target.value)}>
                      {FUNCTIONS.map((f) => <option key={f.id} value={f.id}>{f.label} ({f.fc})</option>)}
                    </select>
                  </Field>
                </div>
                <div className="col-6">
                  <Field label="Data Type">
                    <select className="form-select form-select-sm" value={e.dataType}
                      onChange={(ev) => setE((s) => ({ ...s, dataType: ev.target.value }))}>
                      {typesForFn(e.fn).map((d) => <option key={d.id} value={d.id}>{d.label}</option>)}
                    </select>
                  </Field>
                </div>

                <div className="col-4">
                  <Field label="Address" hint="0–65535">
                    <input className="form-control form-control-sm" type="number" min="0" max="65535"
                      value={e.address} onChange={(ev) => num("address", ev.target.value)} />
                  </Field>
                </div>
                {!str && (
                  <div className="col-4">
                    <Field label="Quantity" hint={bitFn ? "bits" : bool ? "registers" : "elements"}>
                      <input className="form-control form-control-sm" type="number" min="1"
                        value={e.quantity} onChange={(ev) => num("quantity", ev.target.value)} />
                    </Field>
                  </div>
                )}
                <div className="col-4">
                  <Field label="Pool Address" hint="6000–49999">
                    <input className="form-control form-control-sm" type="number" min="6000" max="49999"
                      value={e.poolAddress} onChange={(ev) => num("poolAddress", ev.target.value)} />
                  </Field>
                </div>

                {showLen && (
                  <div className="col-4">
                    <Field label="Length" hint="characters (1–250)">
                      <input className="form-control form-control-sm" type="number" min="1" max="250"
                        value={e.length} onChange={(ev) => num("length", ev.target.value)} />
                    </Field>
                  </div>
                )}
                {showBit && (
                  <div className="col-4">
                    <Field label="Bit" hint="0–15">
                      <input className="form-control form-control-sm" type="number" min="0" max="15"
                        value={e.bit} onChange={(ev) => num("bit", ev.target.value)} />
                    </Field>
                  </div>
                )}
                {showWordOrder(e.dataType) && (
                  <div className="col-6">
                    <Field label="Word Order">
                      <select className="form-select form-select-sm" value={e.wordOrder}
                        onChange={(ev) => setE((s) => ({ ...s, wordOrder: ev.target.value }))}>
                        {WORD_ORDERS.map((w) => <option key={w.id} value={w.id}>{w.label}</option>)}
                      </select>
                    </Field>
                  </div>
                )}
                {showMult && (
                  <div className="col-6">
                    <Field label="Multiplier" hint="raw × multiplier (display only)">
                      <input className="form-control form-control-sm" type="number" step="any"
                        value={e.multiplier} onChange={(ev) => num("multiplier", ev.target.value)} />
                    </Field>
                  </div>
                )}
                {showEnum && (
                  <div className="col-12">
                    <Field label="Enum map" hint="raw → label, display only">
                      <input className="form-control form-control-sm" value={e.enumStr}
                        onChange={(ev) => setE((s) => ({ ...s, enumStr: ev.target.value }))}
                        placeholder="0:Off;1:Run;2:Fault" />
                    </Field>
                  </div>
                )}
              </div>

              <div className="alert alert-secondary py-2 px-3 small mb-0 mt-1 d-flex align-items-center gap-2">
                <i className="bi bi-diagram-3" />
                Stores <strong>{poolWords}</strong> pool word{poolWords === 1 ? "" : "s"} at
                <span className="font-monospace">{e.poolAddress}{poolWords > 1 ? `–${poolEnd}` : ""}</span>
              </div>
            </div>
            <div className="modal-footer">
              <div className="form-check form-switch me-auto mb-0">
                <input className="form-check-input" type="checkbox" role="switch" id="entryEnabled"
                  checked={e.enabled} onChange={(ev) => setE((s) => ({ ...s, enabled: ev.target.checked }))} />
                <label className="form-check-label small" htmlFor="entryEnabled">Enabled</label>
              </div>
              <button className="btn btn-outline-secondary btn-sm" onClick={onCancel}>Cancel</button>
              <button className="btn btn-primary btn-sm" onClick={() => onSave(e)}>Done</button>
            </div>
          </div>
        </div>
      </div>
    </>
  );
}

// Hard errors: a pool footprint that falls outside the R (general) range.
// These block Save --- the firmware would reject them anyway, so we stop the
// user at the UI. Returns an array of human-readable strings (empty = clean).
function poolErrors(reads) {
  const errs = [];
  for (const r of reads) {
    const w = entryWords(r);
    if (w <= 0) continue;
    const start = Number(r.poolAddress);
    const end = start + w - 1;
    const who = r.name || "unnamed";
    if (start < POOL_MIN || end > POOL_MAX)
      errs.push(`"${who}" pool ${start}–${end} is outside the R (general) range ${POOL_MIN}–${POOL_MAX}.`);
  }
  return errs;
}

// Soft warnings: two enabled entries mapping onto the same pool registers.
// Overlap can be an intentional user convention, so we warn but don't block.
function poolWarnings(reads) {
  const warns = [];
  const spans = [];
  for (const r of reads) {
    const w = entryWords(r);
    if (w <= 0 || !r.enabled) continue;
    const start = Number(r.poolAddress);
    spans.push({ who: r.name || "unnamed", start, end: start + w - 1 });
  }
  for (let i = 0; i < spans.length; i++)
    for (let j = i + 1; j < spans.length; j++) {
      const a = spans[i], b = spans[j];
      if (a.start <= b.end && b.start <= a.end)
        warns.push(`"${a.who}" and "${b.who}" overlap in the pool (${Math.max(a.start, b.start)}–${Math.min(a.end, b.end)}).`);
    }
  return warns;
}

// ---- Master tab ----------------------------------------------------------
function MasterTab() {
  // LIVE: connection + poll table are loaded from / saved to the firmware.
  const [conn, setConn] = useState(null);        // null while first load pending
  const [reads, setReads] = useState([]);
  const [source, setSource] = useState(null);    // "live" | "demo"
  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);
  const [saveErr, setSaveErr] = useState(null);
  const [dirty, setDirty] = useState(false);
  const [editing, setEditing] = useState(null);

  const load = async () => {
    setLoading(true);
    setSaveErr(null);
    const { config, source } = await getMasterConfig();
    setConn(config.connection);
    setReads(config.reads);
    setSource(source);
    setDirty(false);
    setLoading(false);
  };
  useEffect(() => { load(); }, []);

  const setC = (k, coerce = (v) => v) => (ev) => {
    const v = ev.target.type === "checkbox" ? ev.target.checked : ev.target.value;
    setConn((c) => ({ ...c, [k]: coerce(v) }));
    setDirty(true);
  };
  const numInt = (v) => (v === "" ? "" : parseInt(v, 10));

  const onEditorSave = (entry) => {
    setReads((rs) => entry.id && rs.some((r) => r.id === entry.id)
      ? rs.map((r) => (r.id === entry.id ? entry : r))
      : [...rs, { ...entry, id: entry.id || nid() }]);
    setEditing(null);
    setDirty(true);
  };
  const removeEntry = (id) => { setReads((rs) => rs.filter((r) => r.id !== id)); setDirty(true); };
  const toggleEntry = (id) => {
    setReads((rs) => rs.map((r) => (r.id === id ? { ...r, enabled: !r.enabled } : r)));
    setDirty(true);
  };

  const onSave = async () => {
    setSaving(true);
    setSaveErr(null);
    try {
      await saveMasterConfig({ connection: conn, reads });
      setDirty(false);
      // Firmware restarts the poller; give it a moment, then reload the persisted
      // (normalized) config so the UI reflects exactly what's on disk.
      setTimeout(() => { load(); }, 2500);
    } catch (err) {
      setSaveErr(err?.message || "save failed");
    } finally {
      setSaving(false);
    }
  };

  if (loading || !conn) {
    return (
      <div className="mdcu-card d-flex align-items-center gap-2">
        <div className="spinner-border spinner-border-sm text-secondary" role="status" />
        <span className="text-secondary small">Loading master configuration…</span>
      </div>
    );
  }

  const errs  = poolErrors(reads);
  const warns = poolWarnings(reads);

  return (
    <>
      <div className="row g-3">
        {/* connection */}
        <div className="col-12 col-lg-7">
          <div className="mdcu-card h-100">
            <div className="d-flex align-items-center justify-content-between mb-3">
              <div className="d-flex align-items-center gap-2">
                <div className="mdcu-stat-label mb-0">Connection</div>
                <span className="badge text-bg-secondary">{conn.transport === "rtu" ? "Modbus RTU" : "Modbus TCP"}</span>
                {source === "demo" && <span className="badge text-bg-secondary">demo</span>}
              </div>
              <div className="form-check form-switch mb-0">
                <input className="form-check-input" type="checkbox" role="switch" id="masterEnabled"
                  checked={conn.enabled} onChange={setC("enabled")} />
                <label className="form-check-label small" htmlFor="masterEnabled">Enabled</label>
              </div>
            </div>

            <div className="row g-3"><div className="col-6">
            <Field label="Device name" hint={deviceNameOk(conn.deviceName) ? `Tags: ${conn.deviceName}.${slug(reads[0]?.name) || "name"}` : "Letters a-z first, then a-z 0-9 _ (max 20)"}>
                <input className={`form-control form-control-sm ${deviceNameOk(conn.deviceName) ? "" : "is-invalid"}`} maxLength={20}
                  value={conn.deviceName} onChange={setC("deviceName")} />
              </Field>
            </div><div className="col-6">
            <Field label="Transport">
              <div className="btn-group btn-group-sm d-flex" role="group">
                {["tcp", "rtu"].map((t) => (
                  <button
                    key={t}
                    type="button"
                    className={`btn ${conn.transport === t ? "btn-primary" : "btn-outline-secondary"}`}
                    onClick={() => { setConn((c) => ({ ...c, transport: t })); setDirty(true); }}
                  >
                    {t === "tcp" ? "Modbus TCP" : "Modbus RTU"}
                  </button>
                ))}
              </div>
            </Field>
            </div></div>

            {conn.transport === "tcp" ? (
              <div className="row g-3">
                <div className="col-6">
                  <Field label="Slave IP Address">
                    <input className="form-control form-control-sm" value={conn.ip} onChange={setC("ip")} placeholder="192.168.1.100" />
                  </Field>
                </div>
                <div className="col-3">
                  <Field label="Port">
                    <input className="form-control form-control-sm" type="number" min="1" max="65535" value={conn.port} onChange={setC("port", numInt)} />
                  </Field>
                </div>
                <div className="col-3">
                  <Field label="Poll (ms)" hint="all entries">
                    <input className="form-control form-control-sm" type="number" min="100" step="100" value={conn.pollMs} onChange={setC("pollMs", numInt)} />
                  </Field>
                </div>
              </div>
            ) : (
              <>
                <div className="row g-3">
                  <div className="col-6">
                    <Field label="Serial Port">
                      <select className="form-select form-select-sm" value={conn.serialPort} onChange={setC("serialPort")}>
                        <option value="/dev/ttyUSB0">Serial 1 (/dev/ttyUSB0)</option>
                        <option value="/dev/ttyUSB1">Serial 2 (/dev/ttyUSB1)</option>
                      </select>
                    </Field>
                  </div>
                  <div className="col-3">
                    <Field label="Baud">
                      <select className="form-select form-select-sm" value={conn.baud} onChange={setC("baud", numInt)}>
                        {[1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200].map((b) => (
                          <option key={b} value={b}>{b}</option>
                        ))}
                      </select>
                    </Field>
                  </div>
                  <div className="col-3">
                    <Field label="Poll (ms)" hint="all entries">
                      <input className="form-control form-control-sm" type="number" min="100" step="100" value={conn.pollMs} onChange={setC("pollMs", numInt)} />
                    </Field>
                  </div>
                </div>
                <div className="row g-3 mt-0">
                  <div className="col-4">
                    <Field label="Parity">
                      <select className="form-select form-select-sm" value={conn.parity} onChange={setC("parity")}>
                        <option value="N">None</option>
                        <option value="E">Even</option>
                        <option value="O">Odd</option>
                      </select>
                    </Field>
                  </div>
                  <div className="col-4">
                    <Field label="Data Bits">
                      <select className="form-select form-select-sm" value={conn.dataBits} onChange={setC("dataBits", numInt)}>
                        <option value={8}>8</option>
                        <option value={7}>7</option>
                      </select>
                    </Field>
                  </div>
                  <div className="col-4">
                    <Field label="Stop Bits">
                      <select className="form-select form-select-sm" value={conn.stopBits} onChange={setC("stopBits", numInt)}>
                        <option value={1}>1</option>
                        <option value={2}>2</option>
                      </select>
                    </Field>
                  </div>
                </div>
              </>
            )}

            <div className="d-flex align-items-center gap-2 mt-2">
              <button className="btn btn-primary btn-sm" disabled={!dirty || saving || errs.length > 0 || !deviceNameOk(conn.deviceName)} onClick={onSave}>
                {saving && <span className="spinner-border spinner-border-sm me-1" role="status" />}
                Save &amp; Apply
              </button>
              <button className="btn btn-outline-secondary btn-sm" disabled={saving} onClick={load}>Reload</button>
              {dirty && !saving && errs.length === 0 && <span className="text-warning small ms-1">Unsaved changes</span>}
              {errs.length > 0 && <span className="text-danger small ms-1">Fix pool range errors to save</span>}
              {saving && <span className="text-secondary small ms-1">Applying — poller restarting…</span>}
            </div>
            {saveErr && (
              <div className="alert alert-danger py-2 px-3 small mb-0 mt-2">
                <i className="bi bi-exclamation-triangle me-1" />{saveErr}
              </div>
            )}
          </div>
        </div>

        {/* live status */}
        <div className="col-12 col-lg-5">
          <MasterStatusCard />
        </div>
      </div>

      {errs.length > 0 && (
        <div className="alert alert-danger py-2 px-3 small mb-0 mt-3">
          <div className="fw-semibold mb-1"><i className="bi bi-x-octagon me-1" />Pool range errors — cannot save</div>
          <ul className="mb-0 ps-3">{errs.map((e, i) => <li key={i}>{e}</li>)}</ul>
        </div>
      )}

      {warns.length > 0 && (
        <div className="alert alert-warning py-2 px-3 small mb-0 mt-3">
          <div className="fw-semibold mb-1"><i className="bi bi-exclamation-triangle me-1" />Pool mapping warnings</div>
          <ul className="mb-0 ps-3">{warns.map((w, i) => <li key={i}>{w}</li>)}</ul>
        </div>
      )}

      {/* poll table */}
      <div className="mdcu-card mt-3">
        <div className="d-flex align-items-center justify-content-between mb-2">
          <div className="mdcu-stat-label mb-0">Poll Table <span className="text-secondary">· {reads.length}</span></div>
          <button className="btn btn-outline-primary btn-sm" onClick={() => setEditing({ ...BLANK_ENTRY })}>
            <i className="bi bi-plus-lg me-1" />Add Read Entry
          </button>
        </div>
        <div className="table-responsive">
          <table className="table table-sm align-middle mb-0">
            <thead>
              <tr className="text-secondary small">
                <th style={{ width: 36 }}></th>
                <th>Name</th><th>Unit</th><th>Function</th>
                <th className="text-end">Address</th><th>Type</th>
                <th className="text-end">Qty</th><th className="text-end">Mult</th>
                <th className="text-end">Pool</th><th></th>
              </tr>
            </thead>
            <tbody>
              {reads.map((r) => {
                const words = entryWords(r);
                const poolCell = words > 1 ? `${r.poolAddress}–${r.poolAddress + words - 1}` : `${r.poolAddress}`;
                return (
                  <tr key={r.id} className={r.enabled ? "" : "opacity-50"}>
                    <td>
                      <span className={`d-inline-block rounded-circle ${r.enabled ? "bg-success" : "bg-secondary"}`}
                        style={{ width: 8, height: 8 }} title={r.enabled ? "Enabled" : "Disabled"} />
                    </td>
                    <td className="fw-semibold">{r.name || <span className="text-secondary fst-italic">unnamed</span>}</td>
                    <td className="small">{r.unitId}</td>
                    <td className="small">{FN[r.fn]?.label} <span className="text-secondary">{FN[r.fn]?.fc}</span></td>
                    <td className="text-end font-monospace small">{r.address}</td>
                    <td className="small">
                      {DT[r.dataType]?.label}
                      {isBool(r.dataType) && !FN[r.fn]?.bits && <span className="text-secondary"> ·bit {r.bit}</span>}
                      {isStr(r.dataType) && <span className="text-secondary"> ·{r.length}c</span>}
                      {showWordOrder(r.dataType) && (DT[r.dataType]?.regs ?? 1) > 1 && <span className="text-secondary"> ·{r.wordOrder}</span>}
                    </td>
                    <td className="text-end small">{isStr(r.dataType) ? "—" : r.quantity}</td>
                    <td className="text-end small text-secondary">{isBool(r.dataType) || isStr(r.dataType) ? "—" : `× ${r.multiplier}`}</td>
                    <td className="text-end font-monospace small">{poolCell}</td>
                    <td className="text-end text-nowrap">
                      <button className="btn btn-link btn-sm p-0 me-2 text-secondary" title="Edit" onClick={() => setEditing(r)}><i className="bi bi-pencil" /></button>
                      <button className="btn btn-link btn-sm p-0 me-2 text-secondary" title={r.enabled ? "Disable" : "Enable"} onClick={() => toggleEntry(r.id)}><i className={`bi ${r.enabled ? "bi-pause" : "bi-play"}`} /></button>
                      <button className="btn btn-link btn-sm p-0 text-danger" title="Delete" onClick={() => removeEntry(r.id)}><i className="bi bi-trash" /></button>
                    </td>
                  </tr>
                );
              })}
              {reads.length === 0 && (
                <tr><td colSpan={10} className="text-center text-secondary small py-3">No read entries. Add one to start polling.</td></tr>
              )}
            </tbody>
          </table>
        </div>
      </div>

      {editing && (
        <EntryEditor entry={editing} onSave={onEditorSave} onCancel={() => setEditing(null)} />
      )}
    </>
  );
}

// ---- Slave tab -----------------------------------------------------------
function SlaveTab() {
  const [cfg, setCfg] = useState(SLAVE_SEED);
  const set = (k) => (e) => setCfg({ ...cfg, [k]: e.target.value });

  return (
    <>
      <div className="alert alert-secondary py-2 px-3 small d-flex align-items-center gap-2 mb-3">
        <i className="bi bi-info-circle" />
        Design preview — the Modbus slave server is not yet backed by firmware. Controls here are inert.
      </div>
      <div className="row g-3">
        <div className="col-12 col-lg-7">
          <div className="mdcu-card h-100">
            <div className="d-flex align-items-center justify-content-between mb-3">
              <div className="mdcu-stat-label mb-0">Server</div>
              <div className="form-check form-switch mb-0">
                <input
                  className="form-check-input"
                  type="checkbox"
                  role="switch"
                  id="slaveEnabled"
                  checked={cfg.enabled}
                  onChange={(e) => setCfg({ ...cfg, enabled: e.target.checked })}
                />
                <label className="form-check-label small" htmlFor="slaveEnabled">Enabled</label>
              </div>
            </div>

            <Field label="Transport">
              <div className="btn-group btn-group-sm" role="group">
                {["tcp", "rtu"].map((t) => (
                  <button
                    key={t}
                    type="button"
                    className={`btn ${cfg.transport === t ? "btn-primary" : "btn-outline-secondary"}`}
                    onClick={() => setCfg({ ...cfg, transport: t })}
                  >
                    {t === "tcp" ? "Modbus TCP" : "Modbus RTU"}
                  </button>
                ))}
              </div>
            </Field>

            <div className="row g-3">
              <div className="col-4">
                <Field label={cfg.transport === "tcp" ? "Listen Port" : "Serial Port"}>
                  {cfg.transport === "tcp" ? (
                    <input className="form-control form-control-sm" value={cfg.listenPort} onChange={set("listenPort")} />
                  ) : (
                    <select className="form-select form-select-sm">
                      <option>Serial 1 (RS-232)</option>
                      <option>Serial 2 (RS-485)</option>
                    </select>
                  )}
                </Field>
              </div>
              <div className="col-4">
                <Field label="Unit / Slave ID">
                  <input className="form-control form-control-sm" value={cfg.unitId} onChange={set("unitId")} />
                </Field>
              </div>
              <div className="col-4">
                <Field label="Max Clients">
                  <input className="form-control form-control-sm" value={cfg.maxClients} onChange={set("maxClients")} />
                </Field>
              </div>
            </div>

            <div className="d-flex gap-2 mt-2">
              <button className="btn btn-primary btn-sm">Save &amp; Apply</button>
            </div>
          </div>
        </div>

        <div className="col-12 col-lg-5">
          <div className="mdcu-card h-100">
            <div className="mdcu-stat-label">Server Status</div>
            <div className="d-flex align-items-center gap-2 my-2">
              <StatusBadge state={SLAVE_STATUS.state} text={SLAVE_STATUS.text} />
              <span className="text-secondary small">{SLAVE_STATUS.clients} client(s) connected</span>
            </div>
            {SLAVE_CLIENTS.length ? (
              <ul className="list-unstyled small mb-0">
                {SLAVE_CLIENTS.map((c) => <li key={c}>{c}</li>)}
              </ul>
            ) : (
              <div className="text-secondary small">No masters connected.</div>
            )}
          </div>
        </div>
      </div>

      {/* exposed register map */}
      <div className="mdcu-card mt-3">
        <div className="d-flex align-items-center justify-content-between mb-2">
          <div className="mdcu-stat-label mb-0">Exposed Register Map <span className="text-secondary">&middot; {SLAVE_MAP.length}</span></div>
          <button className="btn btn-outline-primary btn-sm"><i className="bi bi-plus-lg me-1" />Add Mapping</button>
        </div>
        <div className="table-responsive">
          <table className="table table-sm align-middle mb-0">
            <thead>
              <tr className="text-secondary small">
                <th>Modbus Table</th><th>Address Range</th><th>Pool Source</th><th>Access</th><th></th>
              </tr>
            </thead>
            <tbody>
              {SLAVE_MAP.map((m) => (
                <tr key={m.table}>
                  <td className="fw-semibold">{m.table}</td>
                  <td className="font-monospace small">{m.range}</td>
                  <td className="small">{m.source}</td>
                  <td className="small">
                    <span className={`badge ${m.access.includes("Write") ? "text-bg-primary" : "text-bg-secondary"}`}>{m.access}</span>
                  </td>
                  <td className="text-end">
                    <button className="btn btn-link btn-sm p-0 text-secondary"><i className="bi bi-three-dots" /></button>
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      </div>
    </>
  );
}

// ---- page ----------------------------------------------------------------
const TABS = [
  { id: "master", label: "Master", icon: "bi-broadcast-pin", hint: "Poll field devices" },
  { id: "slave", label: "Slave", icon: "bi-hdd-network", hint: "Serve the pool to SCADA" },
];

export default function Modbus() {
  const [tab, setTab] = useState("master");

  return (
    <>
      <div className="d-flex align-items-center justify-content-between mb-3">
        <p className="text-secondary mb-0">Configure the device as a Modbus master or slave.</p>
      </div>

      <ul className="nav nav-tabs mdcu-tabs mb-3">
        {TABS.map((t) => (
          <li className="nav-item" key={t.id}>
            <button
              className={`nav-link ${tab === t.id ? "active" : ""}`}
              onClick={() => setTab(t.id)}
            >
              <i className={`bi ${t.icon} me-2`} />
              {t.label}
              <span className="d-none d-md-inline text-secondary small ms-2">&middot; {t.hint}</span>
            </button>
          </li>
        ))}
      </ul>

      {tab === "master" ? <MasterTab /> : <SlaveTab />}
    </>
  );
}
