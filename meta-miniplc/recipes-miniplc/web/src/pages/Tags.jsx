import { useMemo, useState } from "react";
import { saveTagEdit, resetTag } from "../api/tags.js";
import { ageText, rawText, valueText } from "../domain/tags.js";
import { useTags } from "../hooks/useTags.js";
import { Quality, TagValue } from "../components/Quality.jsx";

/*
 * Tags --- every value the device knows, whichever driver it comes from: one name,
 * unit, quality and age each. Rendered from the tag descriptors alone; nothing here
 * knows about a protocol.
 */

const SOURCE = { dlms: "DLMS", modbus: "Modbus", sys: "System", plc: "PLC", io: "I/O" };
const QUALITIES = ["good", "stale", "bad", "waiting"];
const TYPE = { bool: "Boolean", string: "String" };
const typeText = (t) => (TYPE[t.type] || t.type.toUpperCase()) + (t.count > 1 ? ` [${t.count}]` : "");
const poolText = (t) => (t.registers > 1 ? `${t.address}–${t.address + t.registers - 1}` : `${t.address}`);

function Field({ label, hint, edited, error, children }) {
  return (
    <div className="mb-3">
      <label className="form-label small text-secondary mb-1">
        {label}{edited && <span className="badge text-bg-info ms-2">edited</span>}
      </label>
      {children}
      {error ? <div className="text-danger small mt-1">{error}</div> : hint && <div className="form-text small">{hint}</div>}
    </div>
  );
}

function TagEditor({ tag, onClose }) {
  const numeric = tag.type !== "bool" && tag.type !== "string";
  const start = {
    label: tag.label, unit: tag.unit, description: tag.description,
    scale: String(tag.scale), offset: String(tag.offset), stale: String(tag.staleMs / 1000),
  };
  const [f, setF] = useState(start);
  const [busy, setBusy] = useState(false);
  const [err, setErr] = useState(null);
  const set = (k) => (ev) => setF((s) => ({ ...s, [k]: ev.target.value }));
  const isNum = (s) => s.trim() !== "" && Number.isFinite(Number(s));
  const bad = {
    scale: numeric && (!isNum(f.scale) || Number(f.scale) === 0) ? "A number other than 0" : "",
    offset: numeric && !isNum(f.offset) ? "A number" : "",
    stale: !isNum(f.stale) || Number(f.stale) < 0.1 || Number(f.stale) > 86400 ? "0.1 to 86400 seconds" : "",
  };
  const changes = () => {
    const c = {};
    for (const k of ["label", "unit", "description"]) if (f[k] !== start[k]) c[k] = f[k];
    if (numeric) for (const k of ["scale", "offset"]) if (Number(f[k]) !== tag[k]) c[k] = Number(f[k]);
    const ms = Math.round(Number(f.stale) * 1000);
    if (ms !== tag.staleMs) c.staleMs = ms;
    return c;
  };
  const invalid = Object.values(bad).some(Boolean);
  const dirty = !invalid && Object.keys(changes()).length > 0;

  const run = async (fn) => {
    setBusy(true);
    setErr(null);
    try {
      await fn();
      onClose();
    } catch (e) {
      setErr(e?.message || "save failed");
      setBusy(false);
    }
  };
  const ed = (k) => tag.edited.includes(k);

  return (
    <>
      <div className="modal-backdrop fade show" />
      <div className="modal fade show d-block" tabIndex="-1" role="dialog" aria-modal="true" aria-labelledby="tagTitle">
        <div className="modal-dialog modal-dialog-centered">
          <form className="modal-content mdcu-modal" onSubmit={(ev) => { ev.preventDefault(); if (dirty && !busy) run(() => saveTagEdit(tag.id, changes())); }}>
            <div className="modal-header">
              <h6 className="modal-title mb-0 font-monospace" id="tagTitle">{tag.id}</h6>
              <button type="button" className="btn-close" aria-label="Close" disabled={busy} onClick={onClose} />
            </div>
            <div className="modal-body">
              <div className="row g-3">
                <div className="col-8">
                  <Field label="Label" edited={ed("label")}>
                    <input className="form-control form-control-sm" maxLength={39} value={f.label} onChange={set("label")} />
                  </Field>
                </div>
                <div className="col-4">
                  <Field label="Unit" edited={ed("unit")}>
                    <input className="form-control form-control-sm" maxLength={15} value={f.unit} onChange={set("unit")} />
                  </Field>
                </div>
              </div>
              {numeric && (
                <div className="row g-3">
                  <div className="col-6">
                    <Field label="Scale" edited={ed("scale")} error={bad.scale} hint="value = raw × scale + offset">
                      <input className="form-control form-control-sm" inputMode="decimal" value={f.scale} onChange={set("scale")} />
                    </Field>
                  </div>
                  <div className="col-6">
                    <Field label="Offset" edited={ed("offset")} error={bad.offset}>
                      <input className="form-control form-control-sm" inputMode="decimal" value={f.offset} onChange={set("offset")} />
                    </Field>
                  </div>
                </div>
              )}
              <Field label="Stale after (seconds)" edited={ed("staleMs")} error={bad.stale}
                hint="Shown as stale when no new value arrives for this long.">
                <input className="form-control form-control-sm" inputMode="decimal" value={f.stale} onChange={set("stale")} />
              </Field>
              <Field label="Description" edited={ed("description")}>
                <input className="form-control form-control-sm" maxLength={127} value={f.description} onChange={set("description")} />
              </Field>
              <div className="text-secondary small">
                {SOURCE[tag.source] || tag.source} · {typeText(tag)} · pool {poolText(tag)} · raw {rawText(tag)} · {tag.errors} failed read{tag.errors === 1 ? "" : "s"}
              </div>
              {err && <div className="alert alert-danger py-2 px-3 small mb-0 mt-2"><i className="bi bi-exclamation-triangle me-1" />{err}</div>}
            </div>
            <div className="modal-footer">
              {tag.edited.length > 0 && (
                <button type="button" className="btn btn-outline-secondary btn-sm me-auto" disabled={busy} onClick={() => run(() => resetTag(tag.id))}>
                  Undo all edits
                </button>
              )}
              <button type="button" className="btn btn-outline-secondary btn-sm" disabled={busy} onClick={onClose}>Cancel</button>
              <button type="submit" className="btn btn-primary btn-sm" disabled={!dirty || busy}>
                {busy && <span className="spinner-border spinner-border-sm me-1" role="status" />}Save
              </button>
            </div>
          </form>
        </div>
      </div>
    </>
  );
}

export default function Tags() {
  const { tags, error, loading } = useTags(1000);
  const [search, setSearch] = useState("");
  const [source, setSource] = useState("");
  const [quality, setQuality] = useState("");
  const [editing, setEditing] = useState(null);      // tag, as it was when opened

  const sources = useMemo(() => [...new Set((tags || []).map((t) => t.source))], [tags]);
  const counts = useMemo(() => {
    const c = Object.fromEntries(QUALITIES.map((q) => [q, 0]));
    for (const t of tags || []) c[t.quality] = (c[t.quality] || 0) + 1;
    return c;
  }, [tags]);
  const s = search.trim().toLowerCase();
  const shown = (tags || []).filter((t) =>
    (!source || t.source === source) && (!quality || t.quality === quality) &&
    (!s || `${t.id} ${t.label} ${t.unit} ${t.description}`.toLowerCase().includes(s)));

  return (
    <>
      <div className="d-flex align-items-center justify-content-between mb-3">
        <div>
          <h5 className="mb-1">Tags</h5>
          <div className="text-secondary small">Every value on the device, with its unit, quality and age.</div>
        </div>
        <span className={`badge text-bg-${error ? "danger" : tags ? "success" : "secondary"}`}>
          {error ? "device not reachable" : tags ? "live" : "loading"}
        </span>
      </div>

      <div className="mdcu-card">
        <div className="d-flex flex-wrap align-items-center gap-2 mb-3">
          <input className="form-control form-control-sm" style={{ maxWidth: 260 }} type="search" aria-label="Search tags"
            placeholder="Search name, label, unit…" value={search} onChange={(ev) => setSearch(ev.target.value)} />
          {sources.length > 1 && (
            <select className="form-select form-select-sm w-auto" aria-label="Source" value={source} onChange={(ev) => setSource(ev.target.value)}>
              <option value="">All sources</option>
              {sources.map((x) => <option key={x} value={x}>{SOURCE[x] || x}</option>)}
            </select>
          )}
          <select className="form-select form-select-sm w-auto" aria-label="Quality" value={quality} onChange={(ev) => setQuality(ev.target.value)}>
            <option value="">Any quality</option>
            {QUALITIES.map((q) => <option key={q} value={q}>{q} ({counts[q]})</option>)}
          </select>
          <span className="text-secondary small ms-auto">{tags ? `${shown.length} of ${tags.length}` : ""}</span>
        </div>

        <div className="table-responsive">
          <table className="table table-sm align-middle mb-0">
            <thead>
              <tr className="text-secondary small">
                <th>Tag</th><th className="text-end">Value</th><th className="ps-3 d-none d-sm-table-cell">Quality</th>
                <th className="text-end d-none d-sm-table-cell">Age</th><th className="ps-3 d-none d-md-table-cell">Type</th><th className="d-none d-md-table-cell">Source</th>
                <th className="text-end d-none d-md-table-cell">Pool</th><th></th>
              </tr>
            </thead>
            <tbody>
              {shown.map((t) => (
                <tr key={t.id}>
                  <td>
                    <div className="fw-semibold">{t.label || t.id}
                      {t.edited.length > 0 && <i className="bi bi-pencil-fill text-info ms-1 small" title={`Edited: ${t.edited.join(", ")}`} />}
                    </div>
                    <div className="text-secondary small font-monospace">{t.id}</div>
                    {t.description && <div className="text-secondary small">{t.description}</div>}
                  </td>
                  <td className="text-end fw-semibold" title={`raw ${rawText(t)}`}>
                    <TagValue tag={t} text={valueText(t)} />
                    {/* on a phone the quality column would scroll out of view */}
                    <div className="d-sm-none fw-normal"><Quality tag={t} wrap /></div>
                  </td>
                  <td className="ps-3 d-none d-sm-table-cell"><Quality tag={t} /></td>
                  <td className="text-end small text-nowrap d-none d-sm-table-cell">{ageText(t.ageMs)}</td>
                  <td className="small text-nowrap ps-3 d-none d-md-table-cell">{typeText(t)}</td>
                  <td className="small d-none d-md-table-cell">{SOURCE[t.source] || t.source}</td>
                  <td className="text-end font-monospace small text-nowrap d-none d-md-table-cell">{poolText(t)}</td>
                  <td className="text-end">
                    <button className="btn btn-link btn-sm p-0 text-secondary" title="Edit" aria-label={`Edit ${t.id}`} onClick={() => setEditing(t)}>
                      <i className="bi bi-pencil" />
                    </button>
                  </td>
                </tr>
              ))}
              {shown.length === 0 && (
                <tr><td colSpan={8} className="text-center text-secondary small py-3">
                  {error ? "The device does not answer." : loading || !tags ? "Loading…"
                    : tags.length ? "No tag matches." : "No tags. Add readings under Configuration."}
                </td></tr>
              )}
            </tbody>
          </table>
        </div>
      </div>

      {editing && <TagEditor key={editing.id} tag={editing} onClose={() => setEditing(null)} />}
    </>
  );
}
