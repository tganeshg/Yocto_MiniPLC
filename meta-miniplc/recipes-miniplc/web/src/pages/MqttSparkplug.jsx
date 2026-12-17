import { useMemo, useState } from "react";
import { getSparkplugConfig, getSparkplugStatus, saveSparkplugConfig } from "../api/mqtt.js";
import { usePoll } from "../hooks/usePoll.js";
import { useTags } from "../hooks/useTags.js";
import {
  spbBadge, spbIdOk, spbPreview, relTimeMs, EDGES, METHODS, METHOD_LABEL,
  ruleSummary, dataSummary, ruleProblems, spbBlankRule, spbCleanRule, inside,
} from "../domain/mqtt.js";
import { valueText } from "../domain/tags.js";
import { BrokerCard, BufferBar, Field, LoadState, Stat, useBrokerSettings } from "../components/MqttBroker.jsx";
import { DataPicker, RefPicker } from "./MqttJson.jsx";

/*
 * IoT > MQTT > Sparkplug B (design 04) --- its own broker first, then the edge node.
 * LIVE: GET/POST /api/config/sparkplug and /api/config/sparkplug/status. A save
 * restarts this publisher only; JSON (MqttJson.jsx) is not touched. sys, io and plc
 * are node metrics, every other tag group is a device. Births carry the tags of the
 * enabled publish rules, any tag of the pool; DATA follows the publish rules (up to 16), the four methods of the
 * JSON page: periodic, trigger bit, value leaves a range, value enters a range. When a
 * rule fires, its tags go out as they are now. The device checks everything again on save.
 */

let _k = 0;
const key = () => `s${++_k}`;
const prepare = (c) => ({ ...c, rules: (c.rules || []).map((r) => ({ ...r, _key: key() })) });

/** The page's own problems that block Save: [text]. */
function spbProblems(cfg) {
  const out = [];
  if (!spbIdOk(cfg.groupId, false)) out.push("Group ID: 1 to 64 characters, no spaces, / + or #");
  if (!spbIdOk(cfg.edgeNodeId, true)) out.push("Edge node ID: no spaces, / + or #");
  if (!spbIdOk(cfg.primaryHostId, true)) out.push("Primary host ID: no spaces, / + or #");
  if (cfg.enabled && !(cfg.rules || []).some((r) => r.enabled)) out.push("Publish rules: at least one rule on");
  return out;
}

function StatusCard({ st, error }) {
  const b = spbBadge(error ? null : st);
  const on = st && st.enabled && st.running && st.state !== "off";
  return (
    <div className="mdcu-card h-100">
      <div className="mdcu-stat-label mb-0">Status</div>
      <div className="d-flex align-items-center gap-2 my-2 flex-wrap">
        <span className={`badge text-bg-${b.color}`}>{b.text}</span>
        {on && st.state === "error" && st.errText && <span className="text-secondary small">{st.errText}</span>}
        {on && st.connected && <span className="text-secondary small">{st.broker}</span>}
        {on && st.primaryHostId && <span className="text-secondary small">primary host {st.primaryHostId}: {st.hostOnline ? "online" : "offline"}</span>}
      </div>
      {on ? (
        <>
          <dl className="row row-cols-2 g-2 small mb-2">
            <Stat label="DATA sent">{st.sent.toLocaleString()}</Stat>
            <Stat label="Last sent">{relTimeMs(st.lastOkMs)}</Stat>
            <Stat label="Births">{st.births}</Stat>
            <Stat label="Last birth">{relTimeMs(st.lastBirthMs)}</Stat>
            <Stat label="Rebirths asked">{st.rebirths}</Stat>
            <Stat label="bdSeq">{st.bdSeq}</Stat>
            <Stat label="Dropped">{st.dropped ? <span className="text-danger">{st.dropped.toLocaleString()}</span> : 0}</Stat>
            <Stat label="Connects">{st.connects}</Stat>
          </dl>
          <BufferBar st={st} what="DATA messages" />
          <div className="small text-secondary mt-2">
            Client <span className="font-monospace">{st.clientId}</span> · node <span className="font-monospace">{st.groupId}/{st.edgeNodeId}</span>
            {" "}· {st.metrics} metrics, {st.devices} device{st.devices === 1 ? "" : "s"}
          </div>
        </>
      ) : (
        <div className="small text-secondary">
          {error ? "The device did not answer." : st?.state === "stopped"
            ? "Sparkplug B is on, but the publisher is not running."
            : "Off. Switch it on, enter the broker and save."}
        </div>
      )}
    </div>
  );
}

// ---- rule editor ---------------------------------------------------------------------
function SpbRuleEditor({ rule, rules, tags, allTags, onSave, onCancel }) {
  const [r, setR] = useState(rule);
  const set = (k, v) => setR((s) => ({ ...s, [k]: v }));
  const setMethod = (m) => setR((s) => spbCleanRule({ ...spbBlankRule(m, s.name), _key: s._key, enabled: s.enabled, data: s.data }));
  const problems = ruleProblems(r, rules.filter((x) => x._key !== r._key))   /* JSON's checks; Sparkplug B has no registers */
    .map((p) => (p.startsWith("Data: at least one") ? "Tags: pick at least one tag, group or All tags" : p));
  const num = (k) => (e) => set(k, e.target.value === "" ? "" : Number(e.target.value));
  const ctl = r.control?.tag != null ? (allTags || []).find((t) => t.id === r.control.tag) : null;
  const ctlInside = ctl && ctl.quality === "good" && typeof ctl.value === "number" ? inside(ctl.value, r.low, r.high) : null;
  return (
    <>
      <div className="modal-backdrop fade show" />
      <div className="modal fade show d-block" tabIndex="-1" role="dialog">
        <div className="modal-dialog modal-dialog-centered modal-lg modal-dialog-scrollable">
          <div className="modal-content mdcu-modal">
            <div className="modal-header">
              <h6 className="modal-title mb-0">{rule._new ? "Add publish rule" : `Edit publish rule ${rule.name}`}</h6>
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
                    <input className="form-check-input" type="checkbox" role="switch" id="spbRuleEn" checked={r.enabled} onChange={(e) => set("enabled", e.target.checked)} />
                    <label className="form-check-label small" htmlFor="spbRuleEn">On</label>
                  </div>
                </div>
              </div>

              {r.method === "periodic" && (
                <div className="row g-3">
                  <div className="col-4">
                    <Field label="Every (seconds)" hint="1 to 3600">
                      <input className="form-control form-control-sm" type="number" min="1" max="3600" value={r.periodSec} onChange={num("periodSec")} />
                    </Field>
                  </div>
                  <div className="col-8 d-flex align-items-center">
                    <div className="form-check">
                      <input className="form-check-input" type="checkbox" id="spbAlign" checked={r.align} onChange={(e) => set("align", e.target.checked)} />
                      <label className="form-check-label small" htmlFor="spbAlign">On the clock (every 60 s at :00, every 900 s at :00, :15, …)</label>
                    </div>
                  </div>
                </div>
              )}

              {r.method === "bit" && (
                <>
                  <Field label="Trigger bit" hint="Bool or integer tag (not 0 = 1), a bit of it, or a bit of a pool register">
                    <RefPicker value={r.trigger} onChange={(v) => set("trigger", v)} tags={allTags} forBit />
                  </Field>
                  <Field label="Send when it changes">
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
                    <RefPicker value={r.control} onChange={(v) => set("control", v)} tags={allTags} />
                  </Field>
                  <div className="row g-3">
                    <div className="col-4"><Field label="Low"><input className="form-control form-control-sm" type="number" step="any" value={r.low} onChange={(e) => set("low", e.target.value)} /></Field></div>
                    <div className="col-4"><Field label="High"><input className="form-control form-control-sm" type="number" step="any" value={r.high} onChange={(e) => set("high", e.target.value)} /></Field></div>
                    <div className="col-4"><Field label="Hysteresis" hint="0 = none"><input className="form-control form-control-sm" type="number" step="any" min="0" value={r.hysteresis} onChange={(e) => set("hysteresis", e.target.value)} /></Field></div>
                  </div>
                  <div className="small text-secondary mb-3">
                    {r.method === "leave_range"
                      ? `Sends once when the value goes below ${r.low} or above ${r.high}; again only after it has come back inside.`
                      : `Sends once when the value comes back between ${r.low} and ${r.high} (also at start, if it starts inside).`}
                    {ctlInside != null && (
                      <span className={`ms-1 fw-semibold ${ctlInside ? "text-success" : "text-warning"}`}>
                        Now {valueText(ctl)}: {ctlInside ? "inside" : "outside"}.
                      </span>
                    )}
                  </div>
                </>
              )}

              <div className="mdcu-stat-label mt-2 mb-1">Tags to send</div>
              <DataPicker data={r.data} onChange={(d) => set("data", d)} tags={tags} tagsOnly />

              {problems.length > 0 && (
                <div className="alert alert-danger py-2 px-3 small mb-0 mt-3">
                  <ul className="mb-0 ps-3">{problems.map((p, i) => <li key={i}>{p}</li>)}</ul>
                </div>
              )}
            </div>
            <div className="modal-footer">
              <button className="btn btn-outline-secondary btn-sm" onClick={onCancel}>Cancel</button>
              <button className="btn btn-primary btn-sm" disabled={problems.length > 0} onClick={() => onSave(spbCleanRule(r))}>
                {rule._new ? "Add" : "Apply"}
              </button>
            </div>
          </div>
        </div>
      </div>
    </>
  );
}

export default function MqttSparkplug() {
  const f = useBrokerSettings(getSparkplugConfig, saveSparkplugConfig, prepare);
  const { cfg, patch } = f;
  const { tags } = useTags(2000);
  const { data: st, error: stErr } = usePoll(getSparkplugStatus, 2000);
  const preview = useMemo(() => spbPreview(cfg, tags), [cfg, tags]);
  const ruleSt = useMemo(() => Object.fromEntries((st?.rules || []).map((x) => [x.name, x])), [st]);
  const [editing, setEditing] = useState(null);

  if (f.loadErr || !cfg) return <LoadState f={f} />;

  const set = (k) => (ev) => patch({ [k]: ev.target.value });
  const node = cfg.edgeNodeId || cfg.defaults?.edgeNodeId || "…";
  const setRules = (fn) => patch((c) => ({ rules: fn(c.rules || []) }));
  const rules = cfg.rules || [];
  const nextName = () => {
    for (let i = 1; ; i++) if (!rules.some((r) => r.name === `rule${i}`)) return `rule${i}`;
  };

  return (
    <>
      <p className="text-secondary mb-3">
        For SCADA hosts that speak Sparkplug B (Ignition and others): the device is an edge node, sys, io and plc are its
        metrics, every other tag group is a device. Births with the tags of the publish rules (names, types and units) after each connect; then
        DATA as the publish rules say: periodic, on a trigger bit, when a value leaves a range or enters a range. Only{" "}
        <span className="font-monospace">Node Control/Rebirth</span> is obeyed; no writes.
      </p>
      {!cfg.saved && (
        <div className="alert alert-info py-2 px-3 small">
          <i className="bi bi-info-circle me-1" />Not set up yet. Enter the broker your SCADA host uses, switch it on and save.
          It is separate from the JSON broker; both can run at the same time.
        </div>
      )}
      {cfg.fileError && <div className="alert alert-warning py-2 px-3 small">The saved settings file is not valid ({cfg.fileError}); Sparkplug B stays off until it is saved again.</div>}

      <div className="row g-3">
        <div className="col-12 col-lg-7">
          <BrokerCard f={f} id="spb" problems={spbProblems(cfg)} />
        </div>
        <div className="col-12 col-lg-5">
          <StatusCard st={st} error={stErr} />
        </div>
      </div>

      <div className="mdcu-card mt-3">
        <div className="d-flex align-items-center gap-2 mb-3">
          <div className="mdcu-stat-label mb-0">Sparkplug B</div>
          <span className="badge text-bg-secondary">spBv1.0</span>
        </div>
        <div className="row g-3">
          <div className="col-12 col-lg-7">
            <div className="row g-3">
              <div className="col-6">
                <Field label="Group ID" hint="Usually the site or plant">
                  <input className={`form-control form-control-sm font-monospace ${spbIdOk(cfg.groupId, false) ? "" : "is-invalid"}`} value={cfg.groupId} onChange={set("groupId")} maxLength={64} />
                </Field>
              </div>
              <div className="col-6">
                <Field label="Edge node ID" hint="Unique in the group. Empty: the default.">
                  <input className={`form-control form-control-sm font-monospace ${spbIdOk(cfg.edgeNodeId, true) ? "" : "is-invalid"}`} value={cfg.edgeNodeId} onChange={set("edgeNodeId")}
                    placeholder={cfg.defaults?.edgeNodeId} maxLength={64} />
                </Field>
              </div>
            </div>
            <div className="row g-3">
              <div className="col-6">
                <Field label="Primary host ID" hint="Optional: births only while this host is online">
                  <input className={`form-control form-control-sm font-monospace ${spbIdOk(cfg.primaryHostId, true) ? "" : "is-invalid"}`} value={cfg.primaryHostId} onChange={set("primaryHostId")} maxLength={64} />
                </Field>
              </div>
            </div>
          </div>
          <div className="col-12 col-lg-5">
            <div className="small">
              <div className="text-secondary mb-1">What the host will see (from the tags now)</div>
              <div className="border rounded p-2" style={{ maxHeight: 260, overflowY: "auto" }}>
                <div><i className="bi bi-hdd-network me-1" /><span className="font-monospace">{cfg.groupId}/{node}</span>
                  <span className="text-secondary"> · node, {preview.node.length + 2} metrics</span></div>
                <div className="font-monospace text-secondary ms-3 text-truncate" title={preview.node.join(", ")}>
                  bdSeq, Node Control/Rebirth{preview.node.length ? `, ${preview.node.join(", ")}` : ""}
                </div>
                {preview.devices.map((dv) => (
                  <div key={dv.name} className="ms-3 mt-1">
                    <div><i className="bi bi-cpu me-1" /><span className="font-monospace">{dv.name}</span>
                      <span className="text-secondary"> · device, {dv.metrics.length} metrics</span></div>
                    <div className="font-monospace text-secondary ms-3 text-truncate" title={dv.metrics.join(", ")}>{dv.metrics.join(", ")}</div>
                  </div>
                ))}
              </div>
              <div className="text-secondary mt-1">
                Topics <span className="font-monospace">spBv1.0/{cfg.groupId}/NBIRTH|NDATA|NDEATH/{node}</span> and
                {" "}<span className="font-monospace">…/DBIRTH|DDATA|DDEATH/{node}/&lt;device&gt;</span>. Quality: 192 good, 0 bad or stale.
              </div>
            </div>
          </div>
        </div>
      </div>
      <div className="mdcu-card mt-3">
        <div className="d-flex align-items-center justify-content-between mb-2 gap-2 flex-wrap">
          <div className="mdcu-stat-label mb-0">Publish rules <span className="text-secondary">· {rules.length} of 16</span></div>
          <button className="btn btn-outline-primary btn-sm" disabled={rules.length >= 16}
            onClick={() => setEditing({ ...spbBlankRule("periodic", nextName()), _key: key(), _new: true })}>
            <i className="bi bi-plus-lg me-1" />Add rule
          </button>
        </div>
        <div className="table-responsive">
          <table className="table table-sm align-middle mb-0">
            <thead>
              <tr className="text-secondary small">
                <th style={{ width: 28 }}></th><th>Name</th><th>Method</th><th>When</th><th>Tags</th>
                <th className="text-end">Fired</th><th>Last</th><th></th>
              </tr>
            </thead>
            <tbody>
              {rules.map((r) => {
                const s = !f.dirty ? ruleSt[r.name] : null;
                return (
                  <tr key={r._key} className={r.enabled ? "" : "opacity-50"}>
                    <td><span className={`d-inline-block rounded-circle ${r.enabled ? "bg-success" : "bg-secondary"}`} style={{ width: 8, height: 8 }} /></td>
                    <td className="fw-semibold">{r.name}</td>
                    <td className="small text-nowrap">{METHOD_LABEL[r.method] || r.method}</td>
                    <td className="small font-monospace text-nowrap">{ruleSummary(r)}</td>
                    <td className="small">{dataSummary(r)}</td>
                    <td className="text-end small" title="DATA messages this rule put tags in">{s ? s.fired.toLocaleString() : "—"}</td>
                    <td className="small text-nowrap">{s ? relTimeMs(s.lastMs) : "—"}</td>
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
              {!rules.length && <tr><td colSpan={8} className="text-center text-secondary small py-3">No rules: the host gets no tags. Add one.</td></tr>}
            </tbody>
          </table>
        </div>
        <div className="small text-secondary mt-2 mb-0">
          When a rule fires, its tags go out as they are now, changed or not (trigger and range rules at most once per second).
          A tag in several rules goes out whenever one of them fires. Only the tags of rules that are on are in the births
          (a trigger or control value is not, unless a rule sends it). Every tag of the pool can be chosen.
          All of one node or device go in one NDATA / DDATA.
        </div>
      </div>

      {editing && (
        <SpbRuleEditor rule={editing} rules={rules} tags={tags} allTags={tags} onCancel={() => setEditing(null)}
          onSave={(r) => {
            setRules((rs) => (rs.some((x) => x._key === r._key) ? rs.map((x) => (x._key === r._key ? r : x)) : [...rs, r]));
            setEditing(null);
          }} />
      )}
    </>
  );
}
