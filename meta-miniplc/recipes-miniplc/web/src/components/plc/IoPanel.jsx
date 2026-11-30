import { useState } from "react";
import { liveText, isFloat } from "../../domain/plc/names.js";
import { TYPES } from "../../domain/plc/project.js";

/* IoPanel --- inputs, outputs and tags in use, with their values. In a simulation the
 * inputs can be switched and typed. */

/* A variable, or the interesting outputs of a block. */
const OUTS = { TON: ["Q", "ET"], TOF: ["Q", "ET"], TP: ["Q", "ET"], TONR: ["Q", "ET"], CTU: ["Q", "CV"], CTD: ["Q", "CV"], CTUD: ["QU", "QD", "CV"], R_TRIG: ["Q"], F_TRIG: ["Q"], SR: ["Q1"], RS: ["Q1"] };
function shownNames(v) {
  if (v.kind === "const" || /\[|ARRAY/i.test(v.type)) return [];
  if (OUTS[v.type]) return OUTS[v.type].map((m) => `${v.name}.${m}`);
  return TYPES.includes(v.type) ? [v.name] : [];
}

function NumIn({ value, onSet, label }) {
  const [t, setT] = useState(null);
  const done = () => { if (t !== null && t.trim() !== "" && Number.isFinite(Number(t))) onSet(Number(t)); setT(null); };
  return <input className="form-control form-control-sm text-end font-monospace plc-num" aria-label={label} inputMode="decimal" value={t ?? value ?? 0} onChange={(ev) => setT(ev.target.value)} onBlur={done}
    onKeyDown={(ev) => { if (ev.key === "Enter") ev.currentTarget.blur(); }} />;
}

export default function IoPanel({ report, live, mode, simInputs, onSet, liveInputs, onLiveInputs, vars, unitName }) {
  const b = report?.binds || [];
  const sim = mode === "sim";
  const name = (x) => (x.kind === "di" ? `io.di${x.addr + 1}` : x.kind === "do" ? `io.do${x.addr + 1}` : x.kind.startsWith("reg") ? `%R${x.addr}:${x.type}` : x.id);
  const by = (k) => b.filter((x) => k.includes(x.kind)).sort((p, q) => (p.kind === q.kind ? p.addr - q.addr : 0));
  const val = (x) => live?.(name(x).toLowerCase());

  const input = (x) => {
    const n = name(x), s = simInputs?.[n], v = val(x);
    return (
      <div key={n} className="plc-io">
        <span className="plc-ioname" title={n}>{n}</span>
        {sim ? (
          <>
            {x.kind === "tag" && <button type="button" className={`btn btn-sm plc-ok ${s?.ok ? "btn-outline-success" : "btn-danger"}`} title="Quality: good or bad" onClick={() => onSet({ [`${n}.OK`]: !s?.ok })}>{s?.ok ? "OK" : "bad"}</button>}
            {x.type === "BOOL" ? (
              <span className="form-check form-switch m-0"><input className="form-check-input" type="checkbox" role="switch" aria-label={n} checked={!!s?.v} onChange={(ev) => onSet({ [n]: ev.target.checked })} /></span>
            ) : <NumIn label={n} value={isFloat(x.type) ? Math.round((s?.v ?? 0) * 1e6) / 1e6 : s?.v} onSet={(q) => onSet({ [n]: q })} />}
          </>
        ) : (
          <>
            {x.kind === "tag" && x.okCell != null && live && <span className={`badge text-bg-${live(`${x.id}.ok`)?.v ? "success" : "danger"}`}>{live(`${x.id}.ok`)?.v ? "OK" : "bad"}</span>}
            <b className={v?.type === "BOOL" && v.v ? "is-on" : ""}>{v ? liveText(v.v, v.type) : "—"}</b>
          </>
        )}
      </div>
    );
  };
  const output = (n, v) => (
    <div key={n} className="plc-io"><span className="plc-ioname" title={n}>{n}</span><b className={v?.type === "BOOL" && v.v ? "is-on" : ""}>{v ? liveText(v.v, v.type) : "—"}</b></div>
  );
  const sect = (title, children) => (children.length ? <div key={title}><div className="plc-iohead">{title}</div>{children}</div> : null);
  return (
    <div className="plc-iopanel">
      {sim && (
        <label className="form-check form-switch small mb-2" title="Copy the device's real input values into the simulation">
          <input className="form-check-input" type="checkbox" checked={liveInputs} onChange={(ev) => onLiveInputs(ev.target.checked)} /> Follow live values
        </label>
      )}
      {sect("Inputs", by(["di"]).map(input))}
      {sect("Device tags", by(["tag"]).map(input))}
      {sect("Registers read", by(["regIn"]).map(input))}
      {sect("Outputs", by(["do"]).map((x) => output(name(x), val(x))))}
      {sect("Registers written", by(["regOut"]).map((x) => output(name(x), val(x))))}
      {sect("PLC tags", by(["plc"]).map((x) => output(x.id, val(x))))}
      {sect(unitName || "Variables", (vars || []).flatMap((v) => shownNames(v)).map((n) => output(n, live?.(n.toLowerCase()))))}
      {!b.length && !(vars || []).length && <div className="text-secondary small">Inputs and outputs the logic uses appear here.</div>}
    </div>
  );
}
