import { useMemo, useState } from "react";
import { getSparkplugConfig, getSparkplugStatus, saveSparkplugConfig } from "../api/mqtt.js";
import { usePoll } from "../hooks/usePoll.js";
import { useTags } from "../hooks/useTags.js";
import { spbBadge, spbIdOk, spbGroupOn, spbPreview, relTimeMs } from "../domain/mqtt.js";
import { BrokerCard, BufferBar, Field, LoadState, Stat, useBrokerSettings } from "../components/MqttBroker.jsx";

/*
 * IoT > MQTT > Sparkplug B (design 04) --- its own broker first, then the edge node.
 * LIVE: GET/POST /api/config/sparkplug and /api/config/sparkplug/status. A save
 * restarts this publisher only; JSON (MqttJson.jsx) is not touched. sys, io and plc
 * are node metrics, every other tag group is a device. Sent by exception: a metric
 * goes out when it changes (more than its deadband) or its quality changes, at most
 * once per minimum interval per node / device. The device checks everything again
 * on save.
 */

/** The page's own problems that block Save: [text]. */
function spbProblems(cfg) {
  const out = [];
  if (!spbIdOk(cfg.groupId, false)) out.push("Group ID: 1 to 64 characters, no spaces, / + or #");
  if (!spbIdOk(cfg.edgeNodeId, true)) out.push("Edge node ID: no spaces, / + or #");
  if (!spbIdOk(cfg.primaryHostId, true)) out.push("Primary host ID: no spaces, / + or #");
  if (!(cfg.minIntervalMs >= 100 && cfg.minIntervalMs <= 60000)) out.push("Minimum interval: 100 to 60000 ms");
  for (const [t, v] of Object.entries(cfg.deadbands || {})) if (v === "" || !(v >= 0)) out.push(`Deadband of ${t}: 0 or more`);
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

export default function MqttSparkplug() {
  const f = useBrokerSettings(getSparkplugConfig, saveSparkplugConfig);
  const { cfg, patch } = f;
  const { tags } = useTags(2000);
  const { data: st, error: stErr } = usePoll(getSparkplugStatus, 2000);
  const preview = useMemo(() => spbPreview(cfg, tags), [cfg, tags]);
  const [dbTag, setDbTag] = useState("");

  if (f.loadErr || !cfg) return <LoadState f={f} />;

  const set = (k) => (ev) => patch({ [k]: ev.target.value });
  const groups = (cfg.tagGroups || []).filter((g) => g !== "mqtt");
  const node = cfg.edgeNodeId || cfg.defaults?.edgeNodeId || "…";
  const numTags = (tags || []).filter((t) => t.type !== "string" && t.type !== "bool" && spbGroupOn(cfg, t.id.split(".")[0]));
  const toggleGroup = (g) => {
    const cur = cfg.groups || groups.filter((x) => spbGroupOn(cfg, x));
    patch({ groups: cur.includes(g) ? cur.filter((x) => x !== g) : [...cur, g] });
  };

  return (
    <>
      <p className="text-secondary mb-3">
        For SCADA hosts that speak Sparkplug B (Ignition and others): the device is an edge node, sys, io and plc are its
        metrics, every other tag group is a device. Births with names, types and units after each connect; then only what
        changes. Only <span className="font-monospace">Node Control/Rebirth</span> is obeyed; no writes.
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
              <div className="col-6">
                <Field label="Minimum interval (ms)" hint="At most one DATA per node / device in this time; the latest value wins">
                  <input className="form-control form-control-sm" type="number" min="100" max="60000" step="100" value={cfg.minIntervalMs}
                    onChange={(e) => patch({ minIntervalMs: e.target.value === "" ? "" : parseInt(e.target.value, 10) })} />
                </Field>
              </div>
            </div>
            <Field label="Tag groups" hint="mqtt.* is never sent">
              <div className="d-flex flex-wrap gap-2">
                {groups.map((g) => (
                  <div className="form-check form-check-inline me-0" key={g}>
                    <input className="form-check-input" type="checkbox" id={`spbg-${g}`} checked={spbGroupOn(cfg, g)} onChange={() => toggleGroup(g)} />
                    <label className="form-check-label small font-monospace" htmlFor={`spbg-${g}`}>{g}</label>
                  </div>
                ))}
              </div>
            </Field>
            <Field label="Deadbands" hint="A metric is sent when it changes by more than this. None: every change.">
              {Object.entries(cfg.deadbands || {}).map(([t, v]) => (
                <div className="input-group input-group-sm mb-1" key={t}>
                  <span className="input-group-text font-monospace flex-grow-1">{t}</span>
                  <input className="form-control" type="number" min="0" step="any" style={{ maxWidth: 110 }} value={v}
                    onChange={(e) => patch({ deadbands: { ...cfg.deadbands, [t]: e.target.value === "" ? "" : Number(e.target.value) } })} />
                  <button className="btn btn-outline-danger" title="Remove" onClick={() => {
                    const d = { ...cfg.deadbands };
                    delete d[t];
                    patch({ deadbands: d });
                  }}><i className="bi bi-x-lg" /></button>
                </div>
              ))}
              <div className="input-group input-group-sm">
                <select className="form-select" value={dbTag} onChange={(e) => setDbTag(e.target.value)}>
                  <option value="">Add a deadband for…</option>
                  {numTags.filter((t) => !(t.id in (cfg.deadbands || {}))).map((t) => <option key={t.id} value={t.id}>{t.id}{t.unit ? ` (${t.unit})` : ""}</option>)}
                </select>
                <button className="btn btn-outline-primary" disabled={!dbTag} onClick={() => { patch({ deadbands: { ...cfg.deadbands, [dbTag]: 0.5 } }); setDbTag(""); }}>Add</button>
              </div>
            </Field>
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
    </>
  );
}
