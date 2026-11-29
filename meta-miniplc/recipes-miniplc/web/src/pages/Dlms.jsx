import { useEffect, useState } from "react";
import {
  getDlmsConfig, saveDlmsConfig, getDlmsStatus,
  DATA_TYPES, DT, OBIS_PRESETS, decodeWords, dlmsBadge,
} from "../api/dlms.js";
import { getRegs } from "../api/regs.js";
import { usePoll } from "../hooks/usePoll.js";

/*
 * DLMS / COSEM --- configure the device as a DLMS CLIENT (master) that reads
 * smart meters over DLMS/TCP (IEC 62056-47).  LIVE: wired to the firmware REST
 * server (GET/POST /api/config/dlms/master and .../status).  The poller is the
 * separate dlms-poller process; it mirrors each reading into the register pool
 * and the table below reads those pool words back, so what you see is what the
 * REST API and touchscreen see.
 *
 * Supported today: Data and Register objects (attribute 2 = value), no
 * authentication or LOW (password) authentication.  Ciphering / HLS and serial
 * (HDLC) transports are not implemented.
 */

const POOL_MIN = 6000;
const POOL_MAX = 49999;
const OBIS_RE = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/;

let _rowId = 0;
const nid = () => `n${Date.now().toString(36)}${(++_rowId).toString(36)}`;

const obisOk = (s) => {
  const m = OBIS_RE.exec(String(s).trim());
  return !!m && m.slice(1).every((x) => Number(x) <= 255);
};
const words = (r) => DT[r.dataType]?.words ?? 0;

// First pool address after every existing reading (new entries default to it
// so they don't overlap), 6100 when the list is empty.
const nextFreePool = (reads) =>
  reads.reduce((m, r) => Math.max(m, Number(r.poolAddress) + words(r)), 6100);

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

function relTime(epochSec) {
  if (!epochSec) return "never";
  const diff = Math.floor(Date.now() / 1000) - epochSec;
  if (diff < 0) return "just now";
  if (diff < 60) return `${diff}s ago`;
  if (diff < 3600) return `${Math.floor(diff / 60)}m ago`;
  return `${Math.floor(diff / 3600)}h ago`;
}

function fmt(n) {
  if (n == null) return "—";
  const x = typeof n === "bigint" ? Number(n) : n;
  return x.toLocaleString(undefined, { maximumFractionDigits: 6 });
}

// ---- live status card ------------------------------------------------------
function StatusCard({ data }) {
  const st = data?.status;
  const badge = dlmsBadge(st);

  const total = (st?.successCount ?? 0) + (st?.errorCount ?? 0);
  const rate = total > 0 ? ((st.successCount / total) * 100).toFixed(1) + "%" : "—";

  return (
    <div className="mdcu-card h-100">
      <div className="d-flex align-items-center justify-content-between">
        <div className="mdcu-stat-label mb-0">Master Status</div>
        {data?.source === "demo" && <span className="badge text-bg-secondary">demo</span>}
      </div>
      <div className="d-flex align-items-center gap-2 my-2">
        <StatusBadge state={badge.state} text={badge.text} />
        <span className="text-secondary small">last poll {relTime(st?.lastUpdateSec)}</span>
      </div>
      <dl className="row row-cols-2 g-2 small mb-0">
        <div className="col d-flex justify-content-between"><dt className="text-secondary fw-normal">Successful reads</dt><dd className="mb-0 fw-semibold">{st?.successCount ?? "—"}</dd></div>
        <div className="col d-flex justify-content-between"><dt className="text-secondary fw-normal">Failed reads</dt><dd className="mb-0 fw-semibold">{st?.errorCount ?? "—"}</dd></div>
        <div className="col d-flex justify-content-between"><dt className="text-secondary fw-normal">Success rate</dt><dd className="mb-0 fw-semibold">{rate}</dd></div>
        <div className="col d-flex justify-content-between"><dt className="text-secondary fw-normal">Enabled</dt><dd className="mb-0 fw-semibold">{st?.enabled ? "Yes" : "No"}</dd></div>
      </dl>
    </div>
  );
}

// ---- read entry editor (controlled modal) ----------------------------------
const BLANK_ENTRY = {
  name: "", enabled: true, obis: "", objectType: "register", attribute: 2,
  dataType: "uint32", multiplier: 1, unit: "", poolAddress: 6100,
};

function EntryEditor({ entry, onSave, onCancel }) {
  const [e, setE] = useState(entry);
  const set = (k, v) => setE((s) => ({ ...s, [k]: v }));
  const num = (k) => (ev) => set(k, ev.target.value === "" ? "" : Number(ev.target.value));

  const applyPreset = (idx) => {
    const p = OBIS_PRESETS[idx];
    if (!p) return;
    setE((s) => ({
      ...s, obis: p.obis, unit: p.unit, dataType: p.dataType, multiplier: p.multiplier,
      name: s.name || p.label.replace(/\s*\(.*\)/, "").replace(/\s+/g, "_"),
    }));
  };

  const w = words(e);
  const poolEnd = Number(e.poolAddress) + w - 1;
  const problems = [];
  if (!obisOk(e.obis)) problems.push("OBIS must be six numbers 0-255, e.g. 1.0.1.8.0.255");
  if (!(Number(e.poolAddress) >= POOL_MIN && poolEnd <= POOL_MAX))
    problems.push(`Pool ${e.poolAddress}–${poolEnd} is outside the R range ${POOL_MIN}–${POOL_MAX}`);
  if (!(Number(e.attribute) >= 1 && Number(e.attribute) <= 20)) problems.push("Attribute must be 1-20");

  return (
    <>
      <div className="modal-backdrop fade show" />
      <div className="modal fade show d-block" tabIndex="-1" role="dialog">
        <div className="modal-dialog modal-dialog-centered">
          <div className="modal-content mdcu-modal">
            <div className="modal-header">
              <h6 className="modal-title mb-0">{entry.id ? "Edit Reading" : "Add Reading"}</h6>
              <button type="button" className="btn-close" onClick={onCancel} />
            </div>
            <div className="modal-body">
              {!entry.id && (
                <Field label="Start from a common OBIS code" hint="Fills OBIS, unit, type and multiplier — all editable.">
                  <select className="form-select form-select-sm" defaultValue="" onChange={(ev) => applyPreset(ev.target.value)}>
                    <option value="" disabled>Choose…</option>
                    {OBIS_PRESETS.map((p, i) => <option key={p.obis} value={i}>{p.label} — {p.obis}</option>)}
                  </select>
                </Field>
              )}
              <div className="row g-3">
                <div className="col-8">
                  <Field label="Name">
                    <input className="form-control form-control-sm" value={e.name} maxLength={39}
                      onChange={(ev) => set("name", ev.target.value)} placeholder="Voltage_L1" />
                  </Field>
                </div>
                <div className="col-4 d-flex align-items-end">
                  <div className="form-check form-switch mb-3">
                    <input className="form-check-input" type="checkbox" role="switch" id="dlEntryEn"
                      checked={e.enabled} onChange={(ev) => set("enabled", ev.target.checked)} />
                    <label className="form-check-label small" htmlFor="dlEntryEn">Enabled</label>
                  </div>
                </div>
              </div>
              <div className="row g-3">
                <div className="col-12 col-md-7">
                  <Field label="OBIS code (logical name)">
                    <input className={`form-control form-control-sm font-monospace ${obisOk(e.obis) || !e.obis ? "" : "is-invalid"}`}
                      value={e.obis} onChange={(ev) => set("obis", ev.target.value)} placeholder="1.0.1.8.0.255" />
                  </Field>
                </div>
                <div className="col-6 col-md-3">
                  <Field label="Object">
                    <select className="form-select form-select-sm" value={e.objectType} onChange={(ev) => set("objectType", ev.target.value)}>
                      <option value="register">Register</option>
                      <option value="data">Data</option>
                    </select>
                  </Field>
                </div>
                <div className="col-6 col-md-2">
                  <Field label="Attr">
                    <input className="form-control form-control-sm" type="number" min="1" max="20" value={e.attribute} onChange={num("attribute")} />
                  </Field>
                </div>
              </div>
              <div className="row g-3">
                <div className="col-6">
                  <Field label="Pool data type" hint="How the raw value is stored in the pool">
                    <select className="form-select form-select-sm" value={e.dataType} onChange={(ev) => set("dataType", ev.target.value)}>
                      {DATA_TYPES.map((d) => <option key={d.id} value={d.id}>{d.label}</option>)}
                    </select>
                  </Field>
                </div>
                <div className="col-3">
                  <Field label="Multiplier" hint="display only">
                    <input className="form-control form-control-sm" type="number" step="any" value={e.multiplier} onChange={num("multiplier")} />
                  </Field>
                </div>
                <div className="col-3">
                  <Field label="Unit">
                    <input className="form-control form-control-sm" value={e.unit} maxLength={7} onChange={(ev) => set("unit", ev.target.value)} placeholder="V" />
                  </Field>
                </div>
              </div>
              <Field label="Pool address" hint={`Occupies ${w} register${w === 1 ? "" : "s"}: ${e.poolAddress}–${poolEnd}`}>
                <input className="form-control form-control-sm" type="number" min={POOL_MIN} max={POOL_MAX} value={e.poolAddress} onChange={num("poolAddress")} />
              </Field>
              {problems.length > 0 && (
                <div className="alert alert-danger py-2 px-3 small mb-0">
                  <ul className="mb-0 ps-3">{problems.map((p, i) => <li key={i}>{p}</li>)}</ul>
                </div>
              )}
            </div>
            <div className="modal-footer">
              <button className="btn btn-outline-secondary btn-sm" onClick={onCancel}>Cancel</button>
              <button className="btn btn-primary btn-sm" disabled={problems.length > 0} onClick={() => onSave(e)}>
                {entry.id ? "Apply" : "Add"}
              </button>
            </div>
          </div>
        </div>
      </div>
    </>
  );
}

// ---- live values: read the pool words behind the saved readings -----------
function useLiveRegs(saved) {
  const live = saved.filter((r) => r.enabled && words(r) > 0);
  const lo = live.length ? Math.min(...live.map((r) => r.poolAddress)) : 0;
  const hi = live.length ? Math.max(...live.map((r) => r.poolAddress + words(r))) : 0;
  const span = hi - lo;
  const ok = live.length > 0 && span > 0 && span <= 500;
  const { data } = usePoll(() => (ok ? getRegs(lo, span) : Promise.resolve(null)), 2000, [lo, span, ok]);
  return { ok, lo, span, data, tooWide: live.length > 0 && span > 500 };
}

function poolErrors(reads) {
  const errs = [];
  for (const r of reads) {
    const w = words(r), end = Number(r.poolAddress) + w - 1;
    if (!(Number(r.poolAddress) >= POOL_MIN && end <= POOL_MAX))
      errs.push(`"${r.name || r.obis}" pool ${r.poolAddress}–${end} is outside the R range ${POOL_MIN}–${POOL_MAX}.`);
  }
  return errs;
}

function poolWarnings(reads) {
  const warns = [];
  const spans = reads.filter((r) => r.enabled && words(r) > 0)
    .map((r) => ({ who: r.name || r.obis, start: Number(r.poolAddress), end: Number(r.poolAddress) + words(r) - 1 }));
  for (let i = 0; i < spans.length; i++)
    for (let j = i + 1; j < spans.length; j++) {
      const a = spans[i], b = spans[j];
      if (a.start <= b.end && b.start <= a.end)
        warns.push(`"${a.who}" and "${b.who}" overlap in the pool (${Math.max(a.start, b.start)}–${Math.min(a.end, b.end)}).`);
    }
  return warns;
}

// ---- page ------------------------------------------------------------------
export default function Dlms() {
  const [conn, setConn] = useState(null);
  const [reads, setReads] = useState([]);
  const [saved, setSaved] = useState([]);       // last persisted reads (drives live values)
  const [source, setSource] = useState(null);
  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);
  const [saveErr, setSaveErr] = useState(null);
  const [dirty, setDirty] = useState(false);
  const [editing, setEditing] = useState(null);

  const load = async () => {
    setLoading(true);
    setSaveErr(null);
    const { config, source } = await getDlmsConfig();
    setConn(config.connection);
    setReads(config.reads);
    setSaved(config.reads);
    setSource(source);
    setDirty(false);
    setLoading(false);
  };
  useEffect(() => { load(); }, []);

  const live = useLiveRegs(saved);
  // The pool keeps the last values after the link drops, so they only count as
  // live while the master is connected.
  const { data: statusData } = usePoll(getDlmsStatus, 2000);
  const linkUp = !!statusData?.status?.connected;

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
      await saveDlmsConfig({ connection: conn, reads });
      setDirty(false);
      // The firmware restarts dlms-poller; reload what was actually persisted.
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
        <span className="text-secondary small">Loading DLMS configuration…</span>
      </div>
    );
  }

  const errs = poolErrors(reads);
  const warns = poolWarnings(reads);
  const lowNoPw = conn.authentication === "low" && !conn.password && !conn.passwordSet;
  const canSave = dirty && !saving && errs.length === 0 && !lowNoPw && reads.length <= 32;

  const valueFor = (r) => {
    if (!linkUp || !live.ok || !live.data || live.data.source !== "live") return null;
    const off = r.poolAddress - live.lo;
    if (off < 0 || off + words(r) > live.data.values.length) return null;
    const raw = decodeWords(live.data.values.slice(off, off + words(r)), r.dataType);
    return raw == null ? null : { raw, scaled: Number(raw) * r.multiplier };
  };
  // Live values reflect the *saved* config; hide them for rows edited since.
  const isSaved = (r) => saved.some((s) => s.id === r.id && s.poolAddress === r.poolAddress
    && s.dataType === r.dataType && s.multiplier === r.multiplier);

  return (
    <>
      <p className="text-secondary mb-3">
        Read smart meters over DLMS/COSEM (IEC 62056) — the device is the client.
        Readings are mirrored into the register pool and shown live below and on the touchscreen.
      </p>

      <div className="row g-3">
        <div className="col-12 col-lg-7">
          <div className="mdcu-card h-100">
            <div className="d-flex align-items-center justify-content-between mb-3">
              <div className="d-flex align-items-center gap-2">
                <div className="mdcu-stat-label mb-0">Connection</div>
                <span className="badge text-bg-secondary">DLMS/TCP</span>
                {source === "demo" && <span className="badge text-bg-secondary">demo</span>}
              </div>
              <div className="form-check form-switch mb-0">
                <input className="form-check-input" type="checkbox" role="switch" id="dlmsEnabled"
                  checked={conn.enabled} onChange={setC("enabled")} />
                <label className="form-check-label small" htmlFor="dlmsEnabled">Enabled</label>
              </div>
            </div>

            <div className="row g-3">
              <div className="col-6">
                <Field label="Meter IP address">
                  <input className="form-control form-control-sm" value={conn.ip} onChange={setC("ip")} placeholder="192.168.1.100" />
                </Field>
              </div>
              <div className="col-3">
                <Field label="Port" hint="4059 = DLMS/TCP">
                  <input className="form-control form-control-sm" type="number" min="1" max="65535" value={conn.port} onChange={setC("port", numInt)} />
                </Field>
              </div>
              <div className="col-3">
                <Field label="Poll (ms)">
                  <input className="form-control form-control-sm" type="number" min="200" step="100" value={conn.pollMs} onChange={setC("pollMs", numInt)} />
                </Field>
              </div>
            </div>
            <div className="row g-3">
              <div className="col-4">
                <Field label="Client address" hint="16 = public">
                  <input className="form-control form-control-sm" type="number" min="1" max="65535" value={conn.clientAddress} onChange={setC("clientAddress", numInt)} />
                </Field>
              </div>
              <div className="col-4">
                <Field label="Server address" hint="logical device">
                  <input className="form-control form-control-sm" type="number" min="1" max="65535" value={conn.serverAddress} onChange={setC("serverAddress", numInt)} />
                </Field>
              </div>
              <div className="col-4">
                <Field label="Authentication">
                  <select className="form-select form-select-sm" value={conn.authentication} onChange={setC("authentication")}>
                    <option value="none">None</option>
                    <option value="low">Low (password)</option>
                  </select>
                </Field>
              </div>
            </div>
            {conn.authentication === "low" && (
              <Field label="Password" hint={conn.passwordSet ? "A password is stored — leave blank to keep it." : "Required for LOW authentication."}>
                <input className="form-control form-control-sm" type="password" autoComplete="new-password" maxLength={31}
                  value={conn.password} onChange={setC("password")}
                  placeholder={conn.passwordSet ? "(unchanged)" : ""} />
              </Field>
            )}

            <div className="d-flex align-items-center gap-2 mt-2">
              <button className="btn btn-primary btn-sm" disabled={!canSave} onClick={onSave}>
                {saving && <span className="spinner-border spinner-border-sm me-1" role="status" />}
                Save &amp; Apply
              </button>
              <button className="btn btn-outline-secondary btn-sm" disabled={saving} onClick={load}>Reload</button>
              {dirty && !saving && canSave && <span className="text-warning small ms-1">Unsaved changes</span>}
              {lowNoPw && <span className="text-danger small ms-1">Enter a password for LOW authentication</span>}
              {errs.length > 0 && <span className="text-danger small ms-1">Fix pool range errors to save</span>}
              {saving && <span className="text-secondary small ms-1">Applying — DLMS poller restarting…</span>}
            </div>
            {saveErr && (
              <div className="alert alert-danger py-2 px-3 small mb-0 mt-2">
                <i className="bi bi-exclamation-triangle me-1" />{saveErr}
              </div>
            )}
          </div>
        </div>
        <div className="col-12 col-lg-5">
          <StatusCard data={statusData} />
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

      <div className="mdcu-card mt-3">
        <div className="d-flex align-items-center justify-content-between mb-2">
          <div className="mdcu-stat-label mb-0">
            Readings <span className="text-secondary">· {reads.length}</span>
            {live.ok && linkUp && <span className="badge text-bg-success ms-2">live</span>}
            {live.ok && !linkUp && <span className="badge text-bg-secondary ms-2">no live data</span>}
          </div>
          <button className="btn btn-outline-primary btn-sm" disabled={reads.length >= 32}
            onClick={() => setEditing({ ...BLANK_ENTRY, poolAddress: nextFreePool(reads) })}>
            <i className="bi bi-plus-lg me-1" />Add Reading
          </button>
        </div>
        <div className="table-responsive">
          <table className="table table-sm align-middle mb-0">
            <thead>
              <tr className="text-secondary small">
                <th style={{ width: 36 }}></th>
                <th>Name</th><th>OBIS</th><th>Object</th><th>Type</th>
                <th className="text-end">Pool</th>
                <th className="text-end">Raw</th><th className="text-end">Value</th><th></th>
              </tr>
            </thead>
            <tbody>
              {reads.map((r) => {
                const w = words(r);
                const poolCell = w > 1 ? `${r.poolAddress}–${r.poolAddress + w - 1}` : `${r.poolAddress}`;
                const v = r.enabled && isSaved(r) ? valueFor(r) : null;
                return (
                  <tr key={r.id} className={r.enabled ? "" : "opacity-50"}>
                    <td>
                      <span className={`d-inline-block rounded-circle ${r.enabled ? "bg-success" : "bg-secondary"}`}
                        style={{ width: 8, height: 8 }} title={r.enabled ? "Enabled" : "Disabled"} />
                    </td>
                    <td className="fw-semibold">{r.name || <span className="text-secondary fst-italic">unnamed</span>}</td>
                    <td className="font-monospace small">{r.obis}</td>
                    <td className="small">{r.objectType === "data" ? "Data" : "Register"} <span className="text-secondary">a{r.attribute}</span></td>
                    <td className="small">{DT[r.dataType]?.label}</td>
                    <td className="text-end font-monospace small">{poolCell}</td>
                    <td className="text-end font-monospace small text-secondary">{v ? fmt(v.raw) : "—"}</td>
                    <td className="text-end fw-semibold">
                      {v ? <>{fmt(v.scaled)} <span className="text-secondary fw-normal small">{r.unit}</span></> : "—"}
                    </td>
                    <td className="text-end text-nowrap">
                      <button className="btn btn-link btn-sm p-0 me-2 text-secondary" title="Edit" onClick={() => setEditing(r)}><i className="bi bi-pencil" /></button>
                      <button className="btn btn-link btn-sm p-0 me-2 text-secondary" title={r.enabled ? "Disable" : "Enable"} onClick={() => toggleEntry(r.id)}><i className={`bi ${r.enabled ? "bi-pause" : "bi-play"}`} /></button>
                      <button className="btn btn-link btn-sm p-0 text-danger" title="Delete" onClick={() => removeEntry(r.id)}><i className="bi bi-trash" /></button>
                    </td>
                  </tr>
                );
              })}
              {reads.length === 0 && (
                <tr><td colSpan={9} className="text-center text-secondary small py-3">No readings. Add one to start polling the meter.</td></tr>
              )}
            </tbody>
          </table>
        </div>
        {live.tooWide && (
          <div className="form-text small mt-2">Live values hidden: the readings' pool addresses span more than 500 registers.</div>
        )}
      </div>

      {editing && <EntryEditor entry={editing} onSave={onEditorSave} onCancel={() => setEditing(null)} />}
    </>
  );
}
