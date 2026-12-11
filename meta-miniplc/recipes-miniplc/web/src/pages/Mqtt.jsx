import { useEffect, useMemo, useState } from "react";
import { getMqttConfig, getMqttStatus, saveMqttConfig } from "../api/mqtt.js";
import { usePoll } from "../hooks/usePoll.js";
import { useTags } from "../hooks/useTags.js";
import { valueText } from "../domain/tags.js";
import { Quality, TagValue } from "../components/Quality.jsx";
import {
  METHODS, METHOD_LABEL, EDGES, REG_TYPES, mqttBadge, ruleSummary, dataSummary, fullTopic,
  ruleProblems, blankRule, cleanRule, tagGroups, relTimeMs, topicOk, inside,
} from "../domain/mqtt.js";

/*
 * IoT > MQTT --- the device publishes tags and pool registers to a broker as JSON
 * (design 03). LIVE: GET/POST /api/config/mqtt and /api/config/mqtt/status. A save
 * restarts the mqtt-publisher process. Up to 16 rules, each one of four methods:
 * periodic, trigger bit, value leaves a range, value enters a range. While the
 * broker cannot be reached, up to 1024 messages wait in memory.
 */

let _k = 0;
const key = () => `r${++_k}`;
const withKeys = (rules) => (rules || []).map((r) => ({ ...r, _key: key() }));
const NUMERIC = (t) => t.type !== "string";
const BITTABLE = (t) => t.type !== "string" && !t.type.startsWith("f");

/* One TLS file: stored or not, replace with a .pem from this PC, or remove.
   value: undefined keep, "" remove, { name, text } new. */
function PemFile({ label, stored, value, onChange, accept = ".pem,.crt,.cer,.key" }) {
  const id = useMemo(() => `pem-${label.replace(/\W/g, "")}`, [label]);
  const pick = (ev) => {
    const f = ev.target.files?.[0];
    ev.target.value = "";
    if (!f) return;
    if (f.size > 32 * 1024) { onChange({ name: f.name, error: "bigger than 32 kB" }); return; }
    const r = new FileReader();
    r.onload = () => onChange({ name: f.name, text: String(r.result) });
    r.readAsText(f);
  };
  let state;
  if (value === "") state = <span className="text-warning">removed on save</span>;
  else if (value?.error) state = <span className="text-danger">{value.name}: {value.error}</span>;
  else if (value) state = <span className="text-info">{value.name} (saved on save)</span>;
  else state = stored ? <span className="text-success"><i className="bi bi-check-lg" /> stored</span> : <span className="text-secondary">none</span>;
  return (
    <div className="d-flex align-items-center gap-2 mb-2 small">
      <span className="text-secondary" style={{ width: 132 }}>{label}</span>
      <span className="flex-grow-1 text-truncate">{state}</span>
      <label className="btn btn-outline-secondary btn-sm mb-0" htmlFor={id}>Choose…</label>
      <input id={id} type="file" accept={accept} className="d-none" onChange={pick} />
      {(stored || value) && value !== "" && (
        <button className="btn btn-outline-danger btn-sm" title="Remove" onClick={() => onChange(stored ? "" : undefined)}><i className="bi bi-x-lg" /></button>
      )}
      {value !== undefined && <button className="btn btn-link btn-sm p-0" onClick={() => onChange(undefined)}>undo</button>}
    </div>
  );
}

function Field({ label, children, hint, className = "mb-3" }) {
  return (
    <div className={className}>
      <label className="form-label small text-secondary mb-1">{label}</label>
      {children}
      {hint && <div className="form-text small">{hint}</div>}
    </div>
  );
}

function Stat({ label, children }) {
  return (
    <div className="col d-flex justify-content-between">
      <dt className="text-secondary fw-normal">{label}</dt>
      <dd className="mb-0 fw-semibold text-end">{children}</dd>
    </div>
  );
}

// ---- status card ---------------------------------------------------------------
function StatusCard({ st, error }) {
  const b = mqttBadge(error ? null : st);
  const on = st && st.enabled && st.running && st.state !== "off";
  const pct = on ? Math.min(100, Math.round((st.buffered / (st.capacity || 1024)) * 100)) : 0;
  return (
    <div className="mdcu-card h-100">
      <div className="mdcu-stat-label mb-0">Status</div>
      <div className="d-flex align-items-center gap-2 my-2 flex-wrap">
        <span className={`badge text-bg-${b.color}`}>{b.text}</span>
        {on && st.state === "error" && st.errText && <span className="text-secondary small">{st.errText}</span>}
        {on && st.state === "connected" && <span className="text-secondary small">{st.broker}</span>}
      </div>
      {on ? (
        <>
          <dl className="row row-cols-2 g-2 small mb-2">
            <Stat label="Sent">{st.sent.toLocaleString()}</Stat>
            <Stat label="Last sent">{relTimeMs(st.lastOkMs)}</Stat>
            <Stat label="Dropped">{st.dropped ? <span className="text-danger">{st.dropped.toLocaleString()}</span> : 0}</Stat>
            <Stat label="Connects">{st.connects}</Stat>
          </dl>
          <div className="small text-secondary mb-1">Buffer: {st.buffered} of {st.capacity || 1024} messages waiting</div>
          <div className="progress" style={{ height: 6 }} title="Messages waiting for the broker">
            <div className={`progress-bar ${pct > 80 ? "bg-danger" : pct > 30 ? "bg-warning" : "bg-success"}`} style={{ width: `${pct}%` }} />
          </div>
          <div className="small text-secondary mt-2 text-truncate" title={st.baseTopic}>
            Client <span className="font-monospace">{st.clientId}</span> · topics under <span className="font-monospace">{st.baseTopic}/</span>
          </div>
          {st.clockSet === false && (
            <div className="small text-warning mt-1"><i className="bi bi-clock me-1" />The clock is not set: messages carry no time.</div>
          )}
        </>
      ) : (
        <div className="small text-secondary">
          {error ? "The device did not answer." : st?.state === "stopped"
            ? "MQTT is on, but the publisher is not running."
            : "MQTT is off. Switch it on, enter the broker and save."}
        </div>
      )}
    </div>
  );
}

// ---- a tag or a register (trigger / control value) -------------------------------
function RefPicker({ value, onChange, tags, forBit }) {
  const isTag = value?.register == null;
  const allowed = (tags || []).filter(forBit ? BITTABLE : NUMERIC);
  const t = isTag ? (tags || []).find((x) => x.id === value?.tag) : null;
  return (
    <div className="row g-2 align-items-end">
      <div className="col-3">
        <select className="form-select form-select-sm" value={isTag ? "tag" : "reg"}
          onChange={(e) => onChange(e.target.value === "tag" ? { tag: allowed[0]?.id || "" } : { register: 6000, ...(forBit ? { bit: 0 } : { type: "u16" }) })}>
          <option value="tag">Tag</option>
          <option value="reg">Register</option>
        </select>
      </div>
      {isTag ? (
        <div className={forBit ? "col-6" : "col-9"}>
          <select className={`form-select form-select-sm ${value?.tag ? "" : "is-invalid"}`} value={value?.tag || ""}
            onChange={(e) => onChange({ ...value, tag: e.target.value })}>
            <option value="" disabled>Choose a tag…</option>
            {value?.tag && !allowed.some((x) => x.id === value.tag) && <option value={value.tag}>{value.tag} (not found)</option>}
            {allowed.map((x) => <option key={x.id} value={x.id}>{x.id}{x.label && x.label !== x.id ? ` — ${x.label}` : ""}</option>)}
          </select>
        </div>
      ) : (
        <>
          <div className={forBit ? "col-6" : "col-5"}>
            <input className="form-control form-control-sm" type="number" min="0" max="49999" value={value.register}
              onChange={(e) => onChange({ ...value, register: e.target.value === "" ? "" : Number(e.target.value) })} title="Pool register" />
          </div>
          {!forBit && (
            <div className="col-4">
              <select className="form-select form-select-sm" value={value.type || "u16"} onChange={(e) => onChange({ ...value, type: e.target.value })}>
                {REG_TYPES.map((x) => <option key={x} value={x}>{x}</option>)}
              </select>
            </div>
          )}
        </>
      )}
      {forBit && (
        <div className="col-3">
          <input className="form-control form-control-sm" type="number" min="0" max={isTag ? 31 : 15}
            placeholder={isTag ? "whole" : "bit"} title={isTag ? "Bit of the value (empty: the value is 0 or not 0)" : "Bit 0-15"}
            value={value?.bit ?? ""} onChange={(e) => {
              const v = { ...value };
              if (e.target.value === "") delete v.bit; else v.bit = Number(e.target.value);
              onChange(v);
            }} />
        </div>
      )}
      {t && (
        <div className="col-12 small text-secondary">
          Now: <TagValue tag={t} text={valueText(t)} /> <Quality tag={t} />
        </div>
      )}
    </div>
  );
}

// ---- what a rule publishes ------------------------------------------------------
function DataPicker({ data, onChange, tags }) {
  const [filter, setFilter] = useState("");
  const groups = tagGroups(tags);
  const items = data.tags || [];
  const has = (x) => items.includes(x);
  const toggle = (x) => onChange({ ...data, tags: has(x) ? items.filter((i) => i !== x) : [...items, x] });
  const shown = (tags || []).filter((t) => !filter || t.id.includes(filter.toLowerCase()));
  const regs = data.registers || [];
  const setReg = (i, k, v) => onChange({ ...data, registers: regs.map((g, j) => (j === i ? { ...g, [k]: v === "" ? "" : Number(v) } : g)) });
  return (
    <>
      <div className="small text-secondary mb-1">Whole groups (new tags of a group are included automatically)</div>
      <div className="d-flex flex-wrap gap-1 mb-2">
        {groups.map((g) => (
          <button key={g} type="button" className={`btn btn-sm ${has(`${g}.*`) ? "btn-primary" : "btn-outline-secondary"}`} onClick={() => toggle(`${g}.*`)}>
            {g}.*
          </button>
        ))}
      </div>
      <div className="small text-secondary mb-1">Single tags</div>
      <input className="form-control form-control-sm mb-1" placeholder="Filter…" value={filter} onChange={(e) => setFilter(e.target.value)} />
      <div className="border rounded p-1 mb-2" style={{ maxHeight: 150, overflowY: "auto" }}>
        {shown.map((t) => {
          const inGroup = has(`${t.id.split(".")[0]}.*`);
          return (
            <div key={t.id} className="form-check small mb-0">
              <input className="form-check-input" type="checkbox" id={`dp-${t.id}`} checked={has(t.id) || inGroup} disabled={inGroup}
                onChange={() => toggle(t.id)} />
              <label className="form-check-label font-monospace" htmlFor={`dp-${t.id}`}>{t.id}</label>
              {t.unit && <span className="text-secondary ms-1">{t.unit}</span>}
            </div>
          );
        })}
        {!shown.length && <div className="text-secondary small px-1">No tags.</div>}
      </div>
      {items.filter((x) => !x.endsWith(".*") && !(tags || []).some((t) => t.id === x)).map((x) => (
        <div key={x} className="small text-warning">
          <i className="bi bi-exclamation-triangle me-1" />{x} does not exist (yet); it is published as soon as it does.
          <button type="button" className="btn btn-link btn-sm p-0 ms-1" onClick={() => toggle(x)}>remove</button>
        </div>
      ))}
      <div className="small text-secondary mb-1 mt-2">Pool registers (raw 16-bit words)</div>
      {regs.map((g, i) => (
        <div key={i} className="row g-2 mb-1 align-items-center">
          <div className="col-5"><input className="form-control form-control-sm" type="number" min="0" max="49999" value={g.start} onChange={(e) => setReg(i, "start", e.target.value)} title="First register" /></div>
          <div className="col-4"><input className="form-control form-control-sm" type="number" min="1" max="256" value={g.count} onChange={(e) => setReg(i, "count", e.target.value)} title="How many" /></div>
          <div className="col-3"><button type="button" className="btn btn-link btn-sm text-danger p-0" onClick={() => onChange({ ...data, registers: regs.filter((_, j) => j !== i) })}>remove</button></div>
        </div>
      ))}
      <button type="button" className="btn btn-outline-secondary btn-sm" disabled={regs.length >= 16}
        onClick={() => onChange({ ...data, registers: [...regs, { start: 6000, count: 1 }] })}>
        <i className="bi bi-plus-lg me-1" />Register range
      </button>
    </>
  );
}

// ---- rule editor ------------------------------------------------------------------
function RuleEditor({ rule, cfg, tags, limits, onSave, onCancel }) {
  const [r, setR] = useState(rule);
  const set = (k, v) => setR((s) => ({ ...s, [k]: v }));
  const setMethod = (m) => setR((s) => cleanRule({ ...blankRule(m, s.name), _key: s._key, enabled: s.enabled, topic: s.topic, data: s.data }));
  const problems = ruleProblems(r, cfg.rules.filter((x) => x._key !== r._key), limits);
  const ctl = r.control?.tag != null ? (tags || []).find((t) => t.id === r.control.tag) : null;
  const ctlInside = ctl && ctl.quality === "good" && typeof ctl.value === "number" ? inside(ctl.value, r.low, r.high) : null;
  return (
    <>
      <div className="modal-backdrop fade show" />
      <div className="modal fade show d-block" tabIndex="-1" role="dialog">
        <div className="modal-dialog modal-dialog-centered modal-lg modal-dialog-scrollable">
          <div className="modal-content mdcu-modal">
            <div className="modal-header">
              <h6 className="modal-title mb-0">{rule._new ? "Add rule" : `Edit rule ${rule.name}`}</h6>
              <button type="button" className="btn-close" onClick={onCancel} />
            </div>
            <div className="modal-body">
              <div className="row g-3">
                <div className="col-5">
                  <Field label="Name" hint="a-z 0-9 _ -, up to 32">
                    <input className={`form-control form-control-sm ${/^[a-z0-9_-]{1,32}$/.test(r.name) ? "" : "is-invalid"}`} value={r.name}
                      onChange={(e) => set("name", e.target.value.toLowerCase())} maxLength={32} />
                  </Field>
                </div>
                <div className="col-5">
                  <Field label="Method">
                    <select className="form-select form-select-sm" value={r.method} onChange={(e) => setMethod(e.target.value)}>
                      {METHODS.map((m) => <option key={m.id} value={m.id}>{m.label}</option>)}
                    </select>
                  </Field>
                </div>
                <div className="col-2 d-flex align-items-end">
                  <div className="form-check form-switch mb-3">
                    <input className="form-check-input" type="checkbox" role="switch" id="mqRuleEn" checked={r.enabled} onChange={(e) => set("enabled", e.target.checked)} />
                    <label className="form-check-label small" htmlFor="mqRuleEn">On</label>
                  </div>
                </div>
              </div>

              {r.method === "periodic" && (
                <div className="row g-3">
                  <div className="col-4">
                    <Field label="Every (seconds)" hint="1 to 3600">
                      <input className="form-control form-control-sm" type="number" min="1" max="3600" value={r.periodSec}
                        onChange={(e) => set("periodSec", e.target.value === "" ? "" : Number(e.target.value))} />
                    </Field>
                  </div>
                  <div className="col-8 d-flex align-items-center">
                    <div className="form-check">
                      <input className="form-check-input" type="checkbox" id="mqAlign" checked={r.align} onChange={(e) => set("align", e.target.checked)} />
                      <label className="form-check-label small" htmlFor="mqAlign">On the clock (every 60 s at :00, every 900 s at :00, :15, …)</label>
                    </div>
                  </div>
                </div>
              )}

              {r.method === "bit" && (
                <>
                  <Field label="Trigger bit" hint="Bool or integer tag (not 0 = 1), a bit of it, or a bit of a pool register">
                    <RefPicker value={r.trigger} onChange={(v) => set("trigger", v)} tags={tags} forBit />
                  </Field>
                  <Field label="Publish when it changes">
                    <div className="btn-group btn-group-sm">
                      {EDGES.map((e) => (
                        <button key={e.id} type="button" className={`btn ${r.edge === e.id ? "btn-primary" : "btn-outline-secondary"}`} onClick={() => set("edge", e.id)}>{e.label}</button>
                      ))}
                    </div>
                  </Field>
                </>
              )}

              {r.method.endsWith("range") && (
                <>
                  <Field label="Control value">
                    <RefPicker value={r.control} onChange={(v) => set("control", v)} tags={tags} />
                  </Field>
                  <div className="row g-3">
                    <div className="col-4"><Field label="Low"><input className="form-control form-control-sm" type="number" step="any" value={r.low} onChange={(e) => set("low", e.target.value)} /></Field></div>
                    <div className="col-4"><Field label="High"><input className="form-control form-control-sm" type="number" step="any" value={r.high} onChange={(e) => set("high", e.target.value)} /></Field></div>
                    <div className="col-4"><Field label="Hysteresis" hint="0 = none"><input className="form-control form-control-sm" type="number" step="any" min="0" value={r.hysteresis} onChange={(e) => set("hysteresis", e.target.value)} /></Field></div>
                  </div>
                  <div className="small text-secondary mb-3">
                    {r.method === "leave_range"
                      ? `Publishes once when the value goes below ${r.low} or above ${r.high}; again only after it has come back inside.`
                      : `Publishes once when the value comes back between ${r.low} and ${r.high} (also at start, if it starts inside).`}
                    {ctlInside != null && (
                      <span className={`ms-1 fw-semibold ${ctlInside ? "text-success" : "text-warning"}`}>
                        Now {valueText(ctl)}: {ctlInside ? "inside" : "outside"}.
                      </span>
                    )}
                  </div>
                </>
              )}

              <div className="mdcu-stat-label mt-2 mb-1">Data to publish</div>
              <DataPicker data={r.data} onChange={(d) => set("data", d)} tags={tags} />

              <div className="row g-3 mt-1">
                <div className="col-12">
                  <Field label="Topic (optional)" hint={<>Full topic: <span className="font-monospace">{fullTopic(cfg, r)}</span></>} className="mb-0">
                    <input className={`form-control form-control-sm font-monospace ${topicOk(r.topic || "") ? "" : "is-invalid"}`} value={r.topic}
                      placeholder={`data/${r.name || "name"}`} onChange={(e) => set("topic", e.target.value)} maxLength={96} />
                  </Field>
                </div>
              </div>

              {problems.length > 0 && (
                <div className="alert alert-danger py-2 px-3 small mb-0 mt-3">
                  <ul className="mb-0 ps-3">{problems.map((p, i) => <li key={i}>{p}</li>)}</ul>
                </div>
              )}
            </div>
            <div className="modal-footer">
              <button className="btn btn-outline-secondary btn-sm" onClick={onCancel}>Cancel</button>
              <button className="btn btn-primary btn-sm" disabled={problems.length > 0} onClick={() => onSave(cleanRule(r))}>
                {rule._new ? "Add" : "Apply"}
              </button>
            </div>
          </div>
        </div>
      </div>
    </>
  );
}

// ---- page ------------------------------------------------------------------------------
export default function Mqtt() {
  const [cfg, setCfg] = useState(null);
  const [loadErr, setLoadErr] = useState(null);
  const [dirty, setDirty] = useState(false);
  const [saving, setSaving] = useState(false);
  const [saveErr, setSaveErr] = useState(null);
  const [savedMsg, setSavedMsg] = useState(false);
  const [password, setPassword] = useState("");
  const [clearPw, setClearPw] = useState(false);
  const [pem, setPem] = useState({});            // ca, cert, key: see PemFile
  const [editing, setEditing] = useState(null);

  const load = async () => {
    setLoadErr(null);
    try {
      const c = await getMqttConfig();
      setCfg({ ...c, rules: withKeys(c.rules) });
      setDirty(false);
      setPassword("");
      setClearPw(false);
      setPem({});
    } catch (e) {
      setLoadErr(e?.message || "no answer");
    }
  };
  useEffect(() => { load(); }, []);

  const { tags } = useTags(2000);
  const { data: st, error: stErr } = usePoll(getMqttStatus, 2000);
  const ruleSt = useMemo(() => Object.fromEntries((st?.rules || []).map((x) => [x.name, x])), [st]);

  if (loadErr) {
    return <div className="alert alert-danger small"><i className="bi bi-exclamation-triangle me-1" />The device did not answer: {loadErr} <button className="btn btn-link btn-sm" onClick={load}>Try again</button></div>;
  }
  if (!cfg) {
    return (
      <div className="mdcu-card d-flex align-items-center gap-2">
        <div className="spinner-border spinner-border-sm text-secondary" role="status" />
        <span className="text-secondary small">Loading MQTT settings…</span>
      </div>
    );
  }

  const limits = cfg.limits || {};
  const setC = (k, coerce = (v) => v) => (ev) => {
    const v = ev.target.type === "checkbox" ? ev.target.checked : ev.target.value;
    setCfg((c) => ({ ...c, [k]: coerce(v) }));
    setDirty(true);
  };
  const int = (v) => (v === "" ? "" : parseInt(v, 10));
  const setRules = (f) => { setCfg((c) => ({ ...c, rules: f(c.rules) })); setDirty(true); };

  const hostMissing = cfg.enabled && !cfg.host.trim();
  const noRules = cfg.enabled && !cfg.rules.length;
  const badPort = !(cfg.port >= 1 && cfg.port <= 65535);
  const badKa = !(cfg.keepAliveSec >= 5 && cfg.keepAliveSec <= 600);
  const badBase = !topicOk(cfg.baseTopic || "");
  const tls = cfg.tls || { enabled: false, verifyServer: true };
  const stored = cfg.tlsFiles || {};
  const has = (k) => (pem[k] === undefined ? !!stored[k] : pem[k] !== "" && !pem[k]?.error);
  const pemBad = Object.values(pem).some((v) => v?.error);
  const pairBad = has("cert") !== has("key");
  const setTls = (k) => (ev) => {
    const v = ev.target.checked;
    setCfg((c) => {
      const t = { ...(c.tls || { enabled: false, verifyServer: true }), [k]: v };
      let port = c.port;
      if (k === "enabled") port = v && port === 1883 ? 8883 : !v && port === 8883 ? 1883 : port;
      return { ...c, tls: t, port };
    });
    setDirty(true);
  };
  const setPemK = (k) => (v) => { setPem((p) => ({ ...p, [k]: v })); setDirty(true); };
  const canSave = (dirty || !cfg.saved) && !saving && !hostMissing && !noRules && !badPort && !badKa && !badBase && !pemBad && !pairBad;

  const onSave = async () => {
    setSaving(true);
    setSaveErr(null);
    try {
      const files = {};
      for (const k of ["ca", "cert", "key"]) if (pem[k] !== undefined) files[k] = pem[k] === "" ? "" : pem[k].text;
      await saveMqttConfig(cfg, clearPw ? "" : password ? password : undefined, files);
      setDirty(false);
      setSavedMsg(true);
      setTimeout(() => setSavedMsg(false), 4000);
      await load();
    } catch (e) {
      setSaveErr(e?.message || "save failed");
    } finally {
      setSaving(false);
    }
  };

  const nextName = () => {
    for (let i = 1; ; i++) if (!cfg.rules.some((r) => r.name === `rule${i}`)) return `rule${i}`;
  };

  return (
    <>
      <p className="text-secondary mb-3">
        Publish tags and pool registers to an MQTT broker as JSON: periodically, on a trigger bit, or when a value
        leaves or comes back into a range. While the broker cannot be reached, up to 1024 messages wait in memory and
        are sent oldest first afterwards.
      </p>
      {!cfg.saved && (
        <div className="alert alert-info py-2 px-3 small">
          <i className="bi bi-info-circle me-1" />Not set up yet. The rules below are a suggestion: one message every 10 s per tag group.
          Enter the broker, switch MQTT on and save.
        </div>
      )}
      {cfg.fileError && <div className="alert alert-warning py-2 px-3 small">The saved settings file is not valid ({cfg.fileError}); MQTT stays off until it is saved again.</div>}

      <div className="row g-3">
        <div className="col-12 col-lg-7">
          <div className="mdcu-card h-100">
            <div className="d-flex align-items-center justify-content-between mb-3">
              <div className="d-flex align-items-center gap-2">
                <div className="mdcu-stat-label mb-0">Broker</div>
                <span className="badge text-bg-secondary">MQTT 3.1.1 · JSON</span>
              </div>
              <div className="form-check form-switch mb-0">
                <input className="form-check-input" type="checkbox" role="switch" id="mqttEnabled" checked={cfg.enabled} onChange={setC("enabled")} />
                <label className="form-check-label small" htmlFor="mqttEnabled">Enabled</label>
              </div>
            </div>
            <div className="row g-3">
              <div className="col-8">
                <Field label="Host name or IP address">
                  <input className={`form-control form-control-sm ${hostMissing ? "is-invalid" : ""}`} value={cfg.host} onChange={setC("host")} placeholder="broker.example.com" maxLength={253} />
                </Field>
              </div>
              <div className="col-4">
                <Field label="Port" hint="1883, 8883 with TLS">
                  <input className={`form-control form-control-sm ${badPort ? "is-invalid" : ""}`} type="number" min="1" max="65535" value={cfg.port} onChange={setC("port", int)} />
                </Field>
              </div>
            </div>
            <div className="row g-3">
              <div className="col-6">
                <Field label="Client ID" hint="Empty: the default. Must be unique on the broker.">
                  <input className="form-control form-control-sm font-monospace" value={cfg.clientId} onChange={setC("clientId")} placeholder={cfg.defaults?.clientId} maxLength={64} />
                </Field>
              </div>
              <div className="col-6">
                <Field label="Base topic" hint={badBase ? "No spaces, + or #, no / at either end" : `Status at ${(cfg.baseTopic || cfg.defaults?.baseTopic)}/status`}>
                  <input className={`form-control form-control-sm font-monospace ${badBase ? "is-invalid" : ""}`} value={cfg.baseTopic} onChange={setC("baseTopic")}
                    placeholder={cfg.clientId ? `flexidon/${cfg.clientId}` : cfg.defaults?.baseTopic} maxLength={96} />
                </Field>
              </div>
            </div>
            <div className="row g-3">
              <div className="col-6">
                <Field label="User name" hint="Empty: no login">
                  <input className="form-control form-control-sm" value={cfg.username} onChange={setC("username")} autoComplete="off" maxLength={128} />
                </Field>
              </div>
              <div className="col-6">
                <Field label="Password" hint={cfg.passwordSet ? "A password is stored; leave empty to keep it." : "Never shown again after saving."}>
                  <input className="form-control form-control-sm" type="password" autoComplete="new-password" value={password} disabled={clearPw}
                    placeholder={cfg.passwordSet ? "(unchanged)" : ""} onChange={(e) => { setPassword(e.target.value); setDirty(true); }} maxLength={128} />
                  {cfg.passwordSet && (
                    <div className="form-check mt-1">
                      <input className="form-check-input" type="checkbox" id="mqClearPw" checked={clearPw} onChange={(e) => { setClearPw(e.target.checked); setDirty(true); }} />
                      <label className="form-check-label small" htmlFor="mqClearPw">Remove the stored password</label>
                    </div>
                  )}
                </Field>
              </div>
            </div>
            <div className="row g-3">
              <div className="col-4">
                <Field label="Keep-alive (s)" hint="5 to 600">
                  <input className={`form-control form-control-sm ${badKa ? "is-invalid" : ""}`} type="number" min="5" max="600" value={cfg.keepAliveSec} onChange={setC("keepAliveSec", int)} />
                </Field>
              </div>
              <div className="col-4">
                <Field label="QoS" hint="1: the broker confirms each message">
                  <select className="form-select form-select-sm" value={cfg.qos} onChange={setC("qos", int)}>
                    <option value={1}>1 — at least once</option>
                    <option value={0}>0 — at most once</option>
                  </select>
                </Field>
              </div>
              <div className="col-4">
                <Field label="TLS" hint="Encrypted link to the broker">
                  <div className="form-check form-switch">
                    <input className="form-check-input" type="checkbox" role="switch" id="mqTls" checked={tls.enabled} onChange={setTls("enabled")} />
                    <label className="form-check-label small" htmlFor="mqTls">{tls.enabled ? "On" : "Off"}</label>
                  </div>
                </Field>
              </div>
            </div>
            {tls.enabled && (
              <div className="border rounded p-2 mb-3">
                <div className="form-check mb-2">
                  <input className="form-check-input" type="checkbox" id="mqVerify" checked={tls.verifyServer} onChange={setTls("verifyServer")} />
                  <label className="form-check-label small" htmlFor="mqVerify">Check the broker certificate and host name</label>
                </div>
                {!tls.verifyServer && (
                  <div className="alert alert-warning py-1 px-2 small"><i className="bi bi-shield-exclamation me-1" />
                    Not checking: the link is encrypted, but anyone in between can pretend to be the broker. For tests only.</div>
                )}
                <PemFile label="CA certificate" stored={stored.ca} value={pem.ca} onChange={setPemK("ca")} />
                <div className="form-text small mt-n1 mb-2">None: the public CAs built into the device (for a broker with a public certificate).</div>
                <PemFile label="Client certificate" stored={stored.cert} value={pem.cert} onChange={setPemK("cert")} />
                <PemFile label="Client key" stored={stored.key} value={pem.key} onChange={setPemK("key")} accept=".pem,.key" />
                <div className={`form-text small ${pairBad ? "text-danger" : ""}`}>
                  {pairBad ? "The client certificate and its key go together." : "Only if the broker asks for a client certificate. PEM files, key without a pass phrase. Never shown again after saving."}
                </div>
              </div>
            )}
            <div className="d-flex align-items-center gap-2 flex-wrap">
              <button className="btn btn-primary btn-sm" disabled={!canSave} onClick={onSave}>
                {saving && <span className="spinner-border spinner-border-sm me-1" role="status" />}Save &amp; Apply
              </button>
              <button className="btn btn-outline-secondary btn-sm" disabled={saving} onClick={load}>Reload</button>
              {dirty && !saving && <span className="text-warning small">Unsaved changes</span>}
              {savedMsg && <span className="text-success small"><i className="bi bi-check-lg me-1" />Saved; the publisher restarted.</span>}
              {hostMissing && <span className="text-danger small">Enter the broker</span>}
              {noRules && <span className="text-danger small">Add at least one rule</span>}
            </div>
            {saveErr && <div className="alert alert-danger py-2 px-3 small mb-0 mt-2"><i className="bi bi-exclamation-triangle me-1" />{saveErr}</div>}
          </div>
        </div>
        <div className="col-12 col-lg-5">
          <StatusCard st={st} error={stErr} />
        </div>
      </div>

      <div className="mdcu-card mt-3">
        <div className="d-flex align-items-center justify-content-between mb-2">
          <div className="mdcu-stat-label mb-0">Rules <span className="text-secondary">· {cfg.rules.length} of {limits.rules || 16}</span></div>
          <button className="btn btn-outline-primary btn-sm" disabled={cfg.rules.length >= (limits.rules || 16)}
            onClick={() => setEditing({ ...blankRule("periodic", nextName()), _key: key(), _new: true })}>
            <i className="bi bi-plus-lg me-1" />Add rule
          </button>
        </div>
        <div className="table-responsive">
          <table className="table table-sm align-middle mb-0">
            <thead>
              <tr className="text-secondary small">
                <th style={{ width: 28 }}></th><th>Name</th><th>Method</th><th>When</th><th>Data</th><th>Topic</th>
                <th className="text-end">Sent</th><th className="text-end">Merged</th><th>Last</th><th></th>
              </tr>
            </thead>
            <tbody>
              {cfg.rules.map((r) => {
                const s = !dirty ? ruleSt[r.name] : null;
                return (
                  <tr key={r._key} className={r.enabled ? "" : "opacity-50"}>
                    <td><span className={`d-inline-block rounded-circle ${r.enabled ? "bg-success" : "bg-secondary"}`} style={{ width: 8, height: 8 }} /></td>
                    <td className="fw-semibold">{r.name}</td>
                    <td className="small text-nowrap">{METHOD_LABEL[r.method]}</td>
                    <td className="small font-monospace text-nowrap">{ruleSummary(r)}</td>
                    <td className="small">{dataSummary(r)}</td>
                    <td className="small font-monospace text-truncate" style={{ maxWidth: 220 }} title={fullTopic(cfg, r)}>{fullTopic(cfg, r)}</td>
                    <td className="text-end small">{s ? s.fired : "—"}</td>
                    <td className="text-end small" title="Triggers merged into the next message by the once-per-second limit">{s ? s.suppressed : "—"}</td>
                    <td className="small text-nowrap">{s ? relTimeMs(s.lastFiredMs) : "—"}</td>
                    <td className="text-end text-nowrap">
                      <button className="btn btn-link btn-sm p-0 me-2 text-secondary" title="Edit" onClick={() => setEditing(r)}><i className="bi bi-pencil" /></button>
                      <button className="btn btn-link btn-sm p-0 me-2 text-secondary" title={r.enabled ? "Switch off" : "Switch on"}
                        onClick={() => setRules((rs) => rs.map((x) => (x._key === r._key ? { ...x, enabled: !x.enabled } : x)))}>
                        <i className={`bi ${r.enabled ? "bi-pause" : "bi-play"}`} />
                      </button>
                      <button className="btn btn-link btn-sm p-0 text-danger" title="Delete" onClick={() => setRules((rs) => rs.filter((x) => x._key !== r._key))}><i className="bi bi-trash" /></button>
                    </td>
                  </tr>
                );
              })}
              {!cfg.rules.length && <tr><td colSpan={10} className="text-center text-secondary small py-3">No rules. Add one to publish.</td></tr>}
            </tbody>
          </table>
        </div>
        <div className="small text-secondary mt-2">
          Every message: <span className="font-monospace">{"{ts, seq, rule, cause, values: {tag: {v, q}}, registers}"}</span>.
          Event rules send at most one message per second; triggers in between are merged and counted.
          Also published, retained: <span className="font-monospace">…/status</span> (online, last will) and <span className="font-monospace">…/meta</span> (tags with units).
        </div>
      </div>

      {editing && (
        <RuleEditor rule={editing} cfg={cfg} tags={tags} limits={limits} onCancel={() => setEditing(null)}
          onSave={(r) => {
            setRules((rs) => (rs.some((x) => x._key === r._key) ? rs.map((x) => (x._key === r._key ? r : x)) : [...rs, r]));
            setEditing(null);
          }} />
      )}
    </>
  );
}

