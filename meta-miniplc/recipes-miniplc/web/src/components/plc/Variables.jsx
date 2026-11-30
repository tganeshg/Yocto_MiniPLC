import { useState } from "react";
import { FB_TYPES, TYPES, freeName } from "../../domain/plc/project.js";
import { liveText } from "../../domain/plc/names.js";

/*
 * Variables --- the variables of a program or block, the PLC tags of the project and
 * what to do with device tags that are not good.
 */

function TypeInput({ value, onChange, types, readOnly, label }) {
  const m = /^(.*?)(\[(\d+)\])?$/.exec(value || "");
  const known = types.includes(m[1]) || !m[1];
  if (!known || /^ARRAY/i.test(value)) {
    return <input className="form-control form-control-sm font-monospace" aria-label={label} value={value} readOnly={readOnly} onChange={(ev) => onChange(ev.target.value)} />;
  }
  const array = !!m[2], block = !TYPES.includes(m[1]);
  return (
    <div className="d-flex gap-1">
      <select className="form-select form-select-sm" aria-label={label} value={m[1]} disabled={readOnly} onChange={(ev) => onChange(ev.target.value + (array && TYPES.includes(ev.target.value) ? m[2] : ""))}>
        {types.map((x) => <option key={x}>{x}</option>)}
      </select>
      {!block && (
        <input className="form-control form-control-sm" style={{ width: 62 }} aria-label={`${label}, array size`} title="Array size, empty = single value" placeholder="—" inputMode="numeric"
          value={m[3] || ""} readOnly={readOnly}
          onChange={(ev) => { const n = ev.target.value.replace(/\D/g, "").slice(0, 4); onChange(n ? `${m[1]}[${n}]` : m[1]); }} />
      )}
    </div>
  );
}

function Table({ vars, onChange, types, kinds, readOnly, live, withUnit, noInit, prefix = "" }) {
  const set = (i, k, v) => onChange(vars.map((x, n) => (n === i ? { ...x, [k]: v } : x)));
  const add = () => onChange([...vars, { name: freeName(vars.map((v) => v.name), withUnit ? "tag" : "var"), type: "BOOL", kind: kinds[0][0], init: "", comment: "" }]);
  return (
    <div className="table-responsive">
      <table className="table table-sm align-middle mb-2 plc-vars">
        <thead><tr className="text-secondary small">
          <th>Name</th><th>Type</th>{kinds.length > 1 && <th>Kind</th>}{!noInit && <th>Start value</th>}{withUnit && <th>Unit</th>}
          <th title="Keep the value over a power cut">Retain</th><th>Description</th>{live && <th className="text-end">Value</th>}<th></th>
        </tr></thead>
        <tbody>
          {vars.map((v, i) => {
            const x = live?.(`${prefix}${v.name}`.toLowerCase());
            const fb = !TYPES.includes(String(v.type).replace(/\[.*/, "")) && !/^ARRAY/i.test(v.type);
            return (
              <tr key={i}>
                <td><input className="form-control form-control-sm font-monospace" aria-label="Name" maxLength={31} value={v.name} readOnly={readOnly} onChange={(ev) => set(i, "name", ev.target.value)} /></td>
                <td style={{ minWidth: 150 }}><TypeInput label="Type" value={v.type} types={types} readOnly={readOnly} onChange={(t) => set(i, "type", t)} /></td>
                {kinds.length > 1 && (
                  <td><select className="form-select form-select-sm" aria-label="Kind" value={v.kind || kinds[0][0]} disabled={readOnly} onChange={(ev) => set(i, "kind", ev.target.value)}>
                    {kinds.map(([k, l]) => <option key={k} value={k}>{l}</option>)}</select></td>
                )}
                {!noInit && <td><input className="form-control form-control-sm font-monospace" aria-label="Start value" style={{ minWidth: 80 }} value={v.init ?? ""} placeholder={fb ? "" : "0"} disabled={fb} readOnly={readOnly} onChange={(ev) => set(i, "init", ev.target.value)} /></td>}
                {withUnit && <td><input className="form-control form-control-sm" aria-label="Unit" style={{ minWidth: 60 }} maxLength={15} value={v.unit || ""} readOnly={readOnly} onChange={(ev) => set(i, "unit", ev.target.value)} /></td>}
                <td className="text-center"><input className="form-check-input" type="checkbox" aria-label="Retain" checked={!!v.retain} disabled={readOnly || v.kind === "const"} onChange={(ev) => set(i, "retain", ev.target.checked)} /></td>
                <td><input className="form-control form-control-sm" aria-label="Description" style={{ minWidth: 120 }} maxLength={120} value={v.comment || ""} readOnly={readOnly} onChange={(ev) => set(i, "comment", ev.target.value)} /></td>
                {live && <td className="text-end font-monospace small text-nowrap">{x ? liveText(x.v, x.type) : "—"}</td>}
                <td>{!readOnly && <button type="button" className="btn btn-link btn-sm p-0 text-secondary" title="Delete" aria-label={`Delete ${v.name}`} onClick={() => onChange(vars.filter((_, n) => n !== i))}><i className="bi bi-trash" /></button>}</td>
              </tr>
            );
          })}
          {vars.length === 0 && <tr><td colSpan={9} className="text-secondary small text-center py-3">None yet.</td></tr>}
        </tbody>
      </table>
      {!readOnly && <button type="button" className="btn btn-outline-primary btn-sm" onClick={add}><i className="bi bi-plus-lg me-1" />Add</button>}
    </div>
  );
}

export default function Variables({ unit, isBlock, onUnit, project, onProject, readOnly, live, tags, report }) {
  const [tab, setTab] = useState(unit ? "unit" : "plc");
  const types = [...TYPES, ...FB_TYPES, ...project.blocks.filter((b) => b !== unit).map((b) => b.name)];
  const used = (report?.binds || []).filter((b) => b.kind === "tag");
  const at = (id) => (tags || []).find((t) => t.id === id);
  const policy = (id, p) => {
    const inputs = { ...project.inputs };
    if (p) inputs[id] = p; else delete inputs[id];
    onProject({ ...project, inputs });
  };
  return (
    <div className="plc-pane">
      <ul className="nav nav-pills plc-subtabs mb-3">
        {unit && <li className="nav-item"><button type="button" className={`nav-link${tab === "unit" ? " active" : ""}`} onClick={() => setTab("unit")}>{unit.name}</button></li>}
        <li className="nav-item"><button type="button" className={`nav-link${tab === "plc" ? " active" : ""}`} onClick={() => setTab("plc")}>PLC tags</button></li>
        <li className="nav-item"><button type="button" className={`nav-link${tab === "in" ? " active" : ""}`} onClick={() => setTab("in")}>Device tags used</button></li>
        <li className="nav-item"><button type="button" className={`nav-link${tab === "out" ? " active" : ""}`} onClick={() => setTab("out")}>Outputs and cycle</button></li>
      </ul>
      {tab === "unit" && unit && (
        <Table vars={unit.vars || []} types={types} readOnly={readOnly} live={live} onChange={(vars) => onUnit({ ...unit, vars })}
          kinds={isBlock ? [["local", "Local"], ["input", "Input"], ["output", "Output"], ["const", "Constant"]] : [["local", "Local"], ["const", "Constant"]]} />
      )}
      {tab === "plc" && (
        <>
          <p className="text-secondary small">Shared by all programs as <code>plc.name</code> and shown on the Tags page.</p>
          <Table vars={project.globals} types={types} readOnly={readOnly} live={live} prefix="plc." withUnit kinds={[["local", "Tag"], ["const", "Constant"]]}
            onChange={(globals) => onProject({ ...project, globals })} />
        </>
      )}
      {tab === "in" && (
        <>
          <p className="text-secondary small">What the program sees while a value is stale or bad. <code>tag.OK</code> tells whether it is good.</p>
          <table className="table table-sm align-middle">
            <thead><tr className="text-secondary small"><th>Tag</th><th>When not good</th><th>Substitute</th></tr></thead>
            <tbody>
              {used.map((b) => {
                const p = project.inputs[b.id];
                return (
                  <tr key={b.id}>
                    <td><span className="font-monospace">{b.id}</span><div className="small text-secondary">{at(b.id)?.label} · {b.type}</div></td>
                    <td><select className="form-select form-select-sm w-auto" aria-label={`${b.id} when not good`} disabled={readOnly} value={p?.policy || "hold"} onChange={(ev) => policy(b.id, ev.target.value === "hold" ? null : { policy: "substitute", value: 0 })}>
                      <option value="hold">Keep the last value</option><option value="substitute">Use a substitute</option></select></td>
                    <td>{p && <input className="form-control form-control-sm" style={{ width: 110 }} type="number" step="any" aria-label={`${b.id} substitute`} readOnly={readOnly} value={p.value} onChange={(ev) => policy(b.id, { policy: "substitute", value: Number(ev.target.value) || 0 })} />}</td>
                  </tr>
                );
              })}
              {used.length === 0 && <tr><td colSpan={3} className="text-secondary small text-center py-3">No device tags are used in the logic.</td></tr>}
            </tbody>
          </table>
        </>
      )}
      {tab === "out" && (
        <>
          <label className="d-flex align-items-center gap-2 mb-3">Cycle time
            <input className="form-control form-control-sm" style={{ width: 90 }} type="number" min={5} max={1000} readOnly={readOnly} value={project.cycleMs} onChange={(ev) => onProject({ ...project, cycleMs: Math.round(Number(ev.target.value)) || 0 })} /> ms
          </label>
          <p className="text-secondary small mb-2">Digital outputs when the PLC stops, faults or crashes:</p>
          {[0, 1, 2, 3].map((i) => (
            <label key={i} className="d-flex align-items-center gap-2 mb-1"><span className="font-monospace">io.do{i + 1}</span>
              <select className="form-select form-select-sm w-auto" disabled={readOnly} value={project.outputs.hold[i] ? "hold" : "off"}
                onChange={(ev) => onProject({ ...project, outputs: { hold: project.outputs.hold.map((h, k) => (k === i ? ev.target.value === "hold" : h)) } })}>
                <option value="off">Off</option><option value="hold">Keep the last state</option>
              </select>
            </label>
          ))}
          <p className="text-secondary small mt-3 mb-0"><i className="bi bi-exclamation-triangle me-1" />These are ordinary control functions, not functional safety. Emergency stops must stay hard-wired.</p>
        </>
      )}
    </div>
  );
}
