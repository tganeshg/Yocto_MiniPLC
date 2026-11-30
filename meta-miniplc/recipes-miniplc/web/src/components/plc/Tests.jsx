import { useState } from "react";
import { freeName } from "../../domain/plc/project.js";

/*
 * Tests --- saved scenarios: set values, let scans or time pass, expect values. They run
 * on the device in a simulator; real inputs and outputs are not touched.
 */

const toValue = (s) => {
  const t = String(s).trim();
  if (/^(true|on)$/i.test(t)) return true;
  if (/^(false|off)$/i.test(t)) return false;
  const r = /^(-?[\d.]+)\s*\.\.\s*(-?[\d.]+)$/.exec(t);
  if (r) return { min: Number(r[1]), max: Number(r[2]) };
  const m = /^t#(.+)$/i.exec(t);
  if (m) {
    let ms = 0;
    for (const x of m[1].matchAll(/([\d.]+)(ms|d|h|m|s)/gi)) ms += Number(x[1]) * { d: 864e5, h: 36e5, m: 6e4, s: 1e3, ms: 1 }[x[2].toLowerCase()];
    return ms;
  }
  return t !== "" && Number.isFinite(Number(t)) ? Number(t) : t;
};
const fromValue = (v) => (v && typeof v === "object" ? `${v.min ?? ""}..${v.max ?? ""}` : String(v));

/* Rows of "name = value". Kept as text while typing. */
function Pairs({ title, obj, onChange, names, readOnly }) {
  const [draft, setDraft] = useState(null);
  const rows = draft || Object.entries(obj || {}).map(([k, v]) => [k, fromValue(v)]);
  const put = (next) => {
    setDraft(next);
    onChange(Object.fromEntries(next.filter(([k]) => k.trim()).map(([k, v]) => [k.trim(), toValue(v)])));
  };
  return (
    <div className="plc-pairs">
      <div className="small text-secondary">{title}</div>
      {rows.map(([k, v], i) => (
        <div key={i} className="d-flex gap-1 mb-1">
          <input className="form-control form-control-sm font-monospace" list="plc-test-names" aria-label={`${title} name`} value={k} readOnly={readOnly} spellCheck="false"
            onChange={(ev) => put(rows.map((r, n) => (n === i ? [ev.target.value, r[1]] : r)))} />
          <input className="form-control form-control-sm font-monospace" style={{ width: 96 }} aria-label={`${title} value`} value={v} readOnly={readOnly} spellCheck="false"
            onChange={(ev) => put(rows.map((r, n) => (n === i ? [r[0], ev.target.value] : r)))} onBlur={() => setDraft(null)} />
          {!readOnly && <button type="button" className="btn btn-link btn-sm p-0 text-secondary" aria-label="Remove" onClick={() => { setDraft(null); onChange(Object.fromEntries(rows.filter((_, n) => n !== i).map(([a, b]) => [a, toValue(b)]))); }}><i className="bi bi-x-lg" /></button>}
        </div>
      ))}
      {!readOnly && <button type="button" className="btn btn-link btn-sm p-0" onClick={() => setDraft([...rows, ["", names[0] ? "" : "0"]])}>+ add</button>}
      <datalist id="plc-test-names">{names.map((n) => <option key={n} value={n} />)}</datalist>
    </div>
  );
}

export default function Tests({ project, onProject, names, results, onRun, busy, readOnly }) {
  const tests = project.tests;
  const [open, setOpen] = useState(0);
  const set = (t) => onProject({ ...project, tests: t });
  const setTest = (i, fn) => set(tests.map((t, n) => (n === i ? fn(t) : t)));
  const setStep = (i, k, fn) => setTest(i, (t) => ({ ...t, steps: t.steps.map((s, n) => (n === k ? fn(s) : s)) }));
  const add = () => { set([...tests, { name: freeName(tests.map((t) => t.name), "Test"), steps: [{ set: {}, scans: 1, expect: {} }] }]); setOpen(tests.length); };
  return (
    <div className="plc-pane">
      <div className="d-flex align-items-center gap-2 mb-3">
        <button type="button" className="btn btn-primary btn-sm" disabled={busy || !tests.length} onClick={onRun}>
          {busy ? <span className="spinner-border spinner-border-sm me-1" /> : <i className="bi bi-play-fill me-1" />}Run all tests
        </button>
        {!readOnly && <button type="button" className="btn btn-outline-primary btn-sm" onClick={add}><i className="bi bi-plus-lg me-1" />Add test</button>}
        <span className="text-secondary small">Each test starts from the start values. Failing tests block applying.</span>
      </div>
      {tests.length === 0 && <div className="text-secondary small">No tests yet. A test sets inputs, lets time pass and checks outputs.</div>}
      {tests.map((t, i) => {
        const r = results?.find((x) => x.name === t.name);
        return (
          <div key={i} className="plc-test">
            <div className="d-flex align-items-center gap-2">
              <button type="button" className="btn btn-link btn-sm p-0" aria-label={open === i ? "Close" : "Open"} onClick={() => setOpen(open === i ? -1 : i)}><i className={`bi bi-chevron-${open === i ? "down" : "right"}`} /></button>
              <input className="form-control form-control-sm" style={{ maxWidth: 320 }} aria-label="Test name" value={t.name} readOnly={readOnly} onChange={(ev) => setTest(i, (x) => ({ ...x, name: ev.target.value }))} />
              {r && <span className={`badge text-bg-${r.ok ? "success" : "danger"}`}>{r.ok ? "passed" : "failed"}</span>}
              {r && !r.ok && <span className="text-danger small">step {r.step}: {r.msg}</span>}
              {!readOnly && <button type="button" className="btn btn-link btn-sm p-0 text-secondary ms-auto" title="Delete test" aria-label={`Delete ${t.name}`} onClick={() => set(tests.filter((_, n) => n !== i))}><i className="bi bi-trash" /></button>}
            </div>
            {open === i && (
              <div className="plc-steps">
                {(t.steps || []).map((s, k) => (
                  <div key={k} className={`plc-step${r && !r.ok && r.step === k + 1 ? " is-bad" : ""}`}>
                    <span className="plc-stepno">{k + 1}</span>
                    <Pairs title="Set" obj={s.set} names={names} readOnly={readOnly} onChange={(o) => setStep(i, k, (x) => ({ ...x, set: o }))} />
                    <div className="plc-pairs">
                      <div className="small text-secondary">Then run</div>
                      <div className="d-flex gap-1">
                        <input className="form-control form-control-sm" style={{ width: 80 }} type="number" min={0} aria-label="Amount" readOnly={readOnly} value={s.ms ?? s.scans ?? 1}
                          onChange={(ev) => setStep(i, k, (x) => { const n = Math.max(0, Math.round(Number(ev.target.value))); return x.ms != null ? { ...x, ms: n } : { ...x, scans: n }; })} />
                        <select className="form-select form-select-sm w-auto" aria-label="Unit" disabled={readOnly} value={s.ms != null ? "ms" : "scans"}
                          onChange={(ev) => setStep(i, k, ({ ms, scans, ...x }) => (ev.target.value === "ms" ? { ...x, ms: ms ?? scans ?? 100 } : { ...x, scans: scans ?? ms ?? 1 }))}>
                          <option value="scans">scans</option><option value="ms">ms</option>
                        </select>
                      </div>
                    </div>
                    <Pairs title="Expect" obj={s.expect} names={names} readOnly={readOnly} onChange={(o) => setStep(i, k, (x) => ({ ...x, expect: o }))} />
                    {!readOnly && <button type="button" className="btn btn-link btn-sm p-0 text-secondary ms-auto" title="Delete step" aria-label="Delete step" onClick={() => setTest(i, (x) => ({ ...x, steps: x.steps.filter((_, n) => n !== k) }))}><i className="bi bi-trash" /></button>}
                  </div>
                ))}
                {!readOnly && <button type="button" className="btn btn-outline-secondary btn-sm" onClick={() => setTest(i, (x) => ({ ...x, steps: [...(x.steps || []), { set: {}, scans: 1, expect: {} }] }))}>Add step</button>}
                <span className="text-secondary small ms-2">Values: ON, OFF, numbers, T#5s; in Expect also a range such as 10..20.</span>
              </div>
            )}
          </div>
        );
      })}
    </div>
  );
}
