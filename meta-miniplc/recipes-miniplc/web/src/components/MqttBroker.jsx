import { useEffect, useMemo, useState } from "react";

/*
 * MqttBroker --- what the JSON and the Sparkplug B page share: each has a broker of
 * its own (host, login, certificates) and is saved on its own.
 *   useBrokerSettings(get, save)  settings, edits, password and TLS files, load / save
 *   <BrokerCard f={...}>          the broker form with Save
 */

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

export function Field({ label, children, hint, className = "mb-3" }) {
  return (
    <div className={className}>
      <label className="form-label small text-secondary mb-1">{label}</label>
      {children}
      {hint && <div className="form-text small">{hint}</div>}
    </div>
  );
}

export function Stat({ label, children }) {
  return (
    <div className="col d-flex justify-content-between">
      <dt className="text-secondary fw-normal">{label}</dt>
      <dd className="mb-0 fw-semibold text-end">{children}</dd>
    </div>
  );
}

/** The "Buffer: n of 1024" line and bar of a status card. */
export function BufferBar({ st, what }) {
  const cap = st.capacity || 1024;
  const pct = Math.min(100, Math.round((st.buffered / cap) * 100));
  return (
    <>
      <div className="small text-secondary mb-1">Buffer: {st.buffered} of {cap} {what} waiting</div>
      <div className="progress" style={{ height: 6 }} title="Messages waiting for the broker">
        <div className={`progress-bar ${pct > 80 ? "bg-danger" : pct > 30 ? "bg-warning" : "bg-success"}`} style={{ width: `${pct}%` }} />
      </div>
    </>
  );
}

const int = (v) => (v === "" ? "" : parseInt(v, 10));
const TLS_OFF = { enabled: false, verifyServer: true };

/** `prepare` shapes the loaded settings for the page (stable function). */
export function useBrokerSettings(get, save, prepare = (c) => c) {
  const [cfg, setCfg] = useState(null);
  const [loadErr, setLoadErr] = useState(null);
  const [dirty, setDirty] = useState(false);
  const [saving, setSaving] = useState(false);
  const [saveErr, setSaveErr] = useState(null);
  const [savedMsg, setSavedMsg] = useState(false);
  const [password, setPassword] = useState("");
  const [clearPw, setClearPw] = useState(false);
  const [pem, setPem] = useState({});            // ca, cert, key: see PemFile

  const load = async () => {
    setLoadErr(null);
    setSaveErr(null);
    try {
      const c = await get();
      setCfg(prepare(c));
      setDirty(false);
      setPassword("");
      setClearPw(false);
      setPem({});
    } catch (e) {
      setLoadErr(e?.message || "no answer");
    }
  };
  useEffect(() => { load(); }, []);   // eslint-disable-line react-hooks/exhaustive-deps

  const patch = (p) => { setCfg((c) => ({ ...c, ...(typeof p === "function" ? p(c) : p) })); setDirty(true); };
  const onSave = async () => {
    setSaving(true);
    setSaveErr(null);
    try {
      const files = {};
      for (const k of ["ca", "cert", "key"]) if (pem[k] !== undefined) files[k] = pem[k] === "" ? "" : pem[k].text;
      await save(cfg, clearPw ? "" : password ? password : undefined, files);
      setSavedMsg(true);
      setTimeout(() => setSavedMsg(false), 4000);
      await load();
    } catch (e) {
      setSaveErr(e?.message || "save failed");
    } finally {
      setSaving(false);
    }
  };
  return {
    cfg, patch, load, loadErr, dirty, saving, saveErr, savedMsg, onSave, password, clearPw, pem,
    setPassword: (v) => { setPassword(v); setDirty(true); },
    setClearPw: (v) => { setClearPw(v); setDirty(true); },
    setPem: (k, v) => { setPem((p) => ({ ...p, [k]: v })); setDirty(true); },
  };
}

/** Shown until the settings are there: an error or a spinner, else null. */
export function LoadState({ f }) {
  if (f.loadErr)
    return <div className="alert alert-danger small"><i className="bi bi-exclamation-triangle me-1" />The device did not answer: {f.loadErr} <button className="btn btn-link btn-sm" onClick={f.load}>Try again</button></div>;
  return (
    <div className="mdcu-card d-flex align-items-center gap-2">
      <div className="spinner-border spinner-border-sm text-secondary" role="status" />
      <span className="text-secondary small">Loading the settings…</span>
    </div>
  );
}

/**
 * The broker form. `topicField` sits beside the client ID, `qosField` beside the
 * keep-alive; `problems` are the page's own reasons not to save.
 */
export function BrokerCard({ f, id, title = "Broker", topicField, qosField, problems = [], clientHint }) {
  const { cfg, patch, pem } = f;
  const set = (k, coerce = (v) => v) => (ev) => patch({ [k]: coerce(ev.target.type === "checkbox" ? ev.target.checked : ev.target.value) });
  const tls = cfg.tls || TLS_OFF;
  const stored = cfg.tlsFiles || {};
  const has = (k) => (pem[k] === undefined ? !!stored[k] : pem[k] !== "" && !pem[k]?.error);
  const hostMissing = cfg.enabled && !cfg.host.trim();
  const badPort = !(cfg.port >= 1 && cfg.port <= 65535);
  const badKa = !(cfg.keepAliveSec >= 5 && cfg.keepAliveSec <= 600);
  const pemBad = Object.values(pem).some((v) => v?.error);
  const pairBad = has("cert") !== has("key");
  const setTls = (k) => (ev) => {
    const v = ev.target.checked;
    patch((c) => {
      let port = c.port;
      if (k === "enabled") port = v && port === 1883 ? 8883 : !v && port === 8883 ? 1883 : port;
      return { tls: { ...(c.tls || TLS_OFF), [k]: v }, port };
    });
  };
  const canSave = (f.dirty || !cfg.saved) && !f.saving && !hostMissing && !badPort && !badKa && !pemBad && !pairBad && !problems.length;

  return (
    <div className="mdcu-card h-100">
      <div className="d-flex align-items-center justify-content-between mb-3">
        <div className="d-flex align-items-center gap-2">
          <div className="mdcu-stat-label mb-0">{title}</div>
          <span className="badge text-bg-secondary">MQTT 3.1.1</span>
        </div>
        <div className="form-check form-switch mb-0">
          <input className="form-check-input" type="checkbox" role="switch" id={`${id}Enabled`} checked={cfg.enabled} onChange={set("enabled")} />
          <label className="form-check-label small" htmlFor={`${id}Enabled`}>Enabled</label>
        </div>
      </div>
      <div className="row g-3">
        <div className="col-8">
          <Field label="Host name or IP address">
            <input className={`form-control form-control-sm ${hostMissing ? "is-invalid" : ""}`} value={cfg.host} onChange={set("host")} placeholder="broker.example.com" maxLength={253} />
          </Field>
        </div>
        <div className="col-4">
          <Field label="Port" hint="1883, 8883 with TLS">
            <input className={`form-control form-control-sm ${badPort ? "is-invalid" : ""}`} type="number" min="1" max="65535" value={cfg.port} onChange={set("port", int)} />
          </Field>
        </div>
      </div>
      <div className="row g-3">
        <div className={topicField ? "col-6" : "col-12"}>
          <Field label="Client ID" hint={clientHint || "Empty: the default. Must be unique on the broker."}>
            <input className="form-control form-control-sm font-monospace" value={cfg.clientId} onChange={set("clientId")} placeholder={cfg.defaults?.clientId} maxLength={64} />
          </Field>
        </div>
        {topicField && <div className="col-6">{topicField}</div>}
      </div>
      <div className="row g-3">
        <div className="col-6">
          <Field label="User name" hint="Empty: no login">
            <input className="form-control form-control-sm" value={cfg.username} onChange={set("username")} autoComplete="off" maxLength={128} />
          </Field>
        </div>
        <div className="col-6">
          <Field label="Password" hint={cfg.passwordSet ? "A password is stored; leave empty to keep it." : "Never shown again after saving."}>
            <input className="form-control form-control-sm" type="password" autoComplete="new-password" value={f.password} disabled={f.clearPw}
              placeholder={cfg.passwordSet ? "(unchanged)" : ""} onChange={(e) => f.setPassword(e.target.value)} maxLength={128} />
            {cfg.passwordSet && (
              <div className="form-check mt-1">
                <input className="form-check-input" type="checkbox" id={`${id}ClearPw`} checked={f.clearPw} onChange={(e) => f.setClearPw(e.target.checked)} />
                <label className="form-check-label small" htmlFor={`${id}ClearPw`}>Remove the stored password</label>
              </div>
            )}
          </Field>
        </div>
      </div>
      <div className="row g-3">
        <div className={qosField ? "col-4" : "col-6"}>
          <Field label="Keep-alive (s)" hint="5 to 600">
            <input className={`form-control form-control-sm ${badKa ? "is-invalid" : ""}`} type="number" min="5" max="600" value={cfg.keepAliveSec} onChange={set("keepAliveSec", int)} />
          </Field>
        </div>
        {qosField && <div className="col-4">{qosField}</div>}
        <div className={qosField ? "col-4" : "col-6"}>
          <Field label="TLS" hint="Encrypted link to the broker">
            <div className="form-check form-switch">
              <input className="form-check-input" type="checkbox" role="switch" id={`${id}Tls`} checked={tls.enabled} onChange={setTls("enabled")} />
              <label className="form-check-label small" htmlFor={`${id}Tls`}>{tls.enabled ? "On" : "Off"}</label>
            </div>
          </Field>
        </div>
      </div>
      {tls.enabled && (
        <div className="border rounded p-2 mb-3">
          <div className="form-check mb-2">
            <input className="form-check-input" type="checkbox" id={`${id}Verify`} checked={tls.verifyServer} onChange={setTls("verifyServer")} />
            <label className="form-check-label small" htmlFor={`${id}Verify`}>Check the broker certificate and host name</label>
          </div>
          {!tls.verifyServer && (
            <div className="alert alert-warning py-1 px-2 small"><i className="bi bi-shield-exclamation me-1" />
              Not checking: the link is encrypted, but anyone in between can pretend to be the broker. For tests only.</div>
          )}
          <PemFile label="CA certificate" stored={stored.ca} value={pem.ca} onChange={(v) => f.setPem("ca", v)} />
          <div className="form-text small mt-n1 mb-2">None: the public CAs built into the device (for a broker with a public certificate).</div>
          <PemFile label="Client certificate" stored={stored.cert} value={pem.cert} onChange={(v) => f.setPem("cert", v)} />
          <PemFile label="Client key" stored={stored.key} value={pem.key} onChange={(v) => f.setPem("key", v)} accept=".pem,.key" />
          <div className={`form-text small ${pairBad ? "text-danger" : ""}`}>
            {pairBad ? "The client certificate and its key go together." : "Only if the broker asks for a client certificate. PEM files, key without a pass phrase. Never shown again after saving."}
          </div>
        </div>
      )}
      <div className="d-flex align-items-center gap-2 flex-wrap">
        <button className="btn btn-primary btn-sm" disabled={!canSave} onClick={f.onSave}>
          {f.saving && <span className="spinner-border spinner-border-sm me-1" role="status" />}Save &amp; Apply
        </button>
        <button className="btn btn-outline-secondary btn-sm" disabled={f.saving} onClick={f.load}>Reload</button>
        {f.dirty && !f.saving && <span className="text-warning small">Unsaved changes</span>}
        {f.savedMsg && <span className="text-success small"><i className="bi bi-check-lg me-1" />Saved and applied.</span>}
        {hostMissing && <span className="text-danger small">Enter the broker</span>}
        {problems.length > 0 && <span className="text-danger small">{problems.join(" · ")}</span>}
      </div>
      {f.saveErr && <div className="alert alert-danger py-2 px-3 small mb-0 mt-2"><i className="bi bi-exclamation-triangle me-1" />{f.saveErr}</div>}
    </div>
  );
}
