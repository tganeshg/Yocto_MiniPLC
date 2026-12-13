import { useEffect, useState } from "react";
import { usePoll } from "../../hooks/usePoll.js";
import { getNetwork } from "../../api/network.js";
import { getNetConfig, getNetStatus, saveNetConfig, scanWifi } from "../../api/netcfg.js";
import {
  COUNTRIES, NET_CHANGED, SECURITY, bars, ethState, ipDraft, ipPayload, ipProblem, joinable, moves, wifiState,
} from "../../domain/network.js";

/*
 * Settings > Network --- Ethernet, Wi-Fi (join a network, or be a hotspot), CAN (shown
 * only, settings later) and the device name. Each card applies its own part; the device
 * applies it at once and undoes it after a minute unless it is kept (NetPendingBanner),
 * so a wrong address cannot lock the page out. The display has the same settings
 * (Settings > NETWORK). LIVE: GET /api/config/network, /status every 3 s,
 * /api/system/network every 5 s.
 */

function Dot({ tone }) {
  return <span className={`d-inline-block rounded-circle bg-${tone} me-2`} style={{ width: 8, height: 8 }} />;
}

function Seg({ value, options, onChange, label }) {
  return (
    <div className="btn-group btn-group-sm" role="group" aria-label={label}>
      {options.map(([v, t]) => (
        <button key={v} type="button" className={`btn ${value === v ? "btn-primary" : "btn-outline-secondary"}`}
          aria-pressed={value === v} onClick={() => onChange(v)}>{t}</button>
      ))}
    </div>
  );
}

function Row({ label, children, hint }) {
  return (
    <div className="row g-2 align-items-center mb-2">
      <label className="col-4 col-form-label col-form-label-sm">{label}</label>
      <div className="col-8">{children}{hint && <div className="form-text">{hint}</div>}</div>
    </div>
  );
}

function IpFields({ d, set, id }) {
  const f = (k) => ({ value: d[k], onChange: (e) => set({ ...d, [k]: e.target.value }), className: "form-control form-control-sm", inputMode: "decimal", id: `${id}-${k}` });
  return (
    <>
      <Row label="Address">
        <Seg label="Address" value={d.mode} onChange={(m) => set({ ...d, mode: m })} options={[["dhcp", "Automatic (DHCP)"], ["static", "Fixed"]]} />
      </Row>
      {d.mode === "static" && (
        <>
          <Row label="IP address"><input {...f("address")} placeholder="192.168.1.50" /></Row>
          <Row label="Subnet mask"><input {...f("netmask")} placeholder="255.255.255.0" /></Row>
          <Row label="Gateway"><input {...f("gateway")} placeholder="optional" /></Row>
          <Row label="DNS servers">
            <div className="d-flex gap-2"><input {...f("dns1")} placeholder="optional" /><input {...f("dns2")} placeholder="optional" /></div>
          </Row>
        </>
      )}
    </>
  );
}

function Card({ title, state, children, footer }) {
  return (
    <div className="mdcu-card h-100 d-flex flex-column">
      <div className="d-flex align-items-center justify-content-between mb-2">
        <div className="mdcu-stat-label mb-0">{title}</div>
        {state && <span className="small text-secondary"><Dot tone={state.tone} />{state.text}</span>}
      </div>
      <div className="flex-grow-1">{children}</div>
      {footer && <div className="mt-2">{footer}</div>}
    </div>
  );
}

/* Apply button and the answer of the device. */
function useApply(onSaved) {
  const [busy, setBusy] = useState(false);
  const [msg, setMsg] = useState(null);           // { tone, text, move }
  async function run(part, problem, move) {
    if (problem) { setMsg({ tone: "danger", text: problem }); return; }
    setBusy(true);
    setMsg(null);
    try {
      const r = await saveNetConfig(part);
      onSaved(r);
      setMsg({ tone: "success", text: "Applied. Keep it with the button at the top within a minute.", move });
    } catch (e) {
      // the page may lose the device on purpose: the address moved
      setMsg(move ? { tone: "warning", text: "Applied.", move } : { tone: "danger", text: e.message.replace(/^HTTP \d+ on \S+: /, "") });
    } finally {
      setBusy(false);
    }
  }
  const view = (label, onClick) => (
    <div className="d-flex align-items-start gap-2">
      <div className="flex-grow-1 small">
        {msg && <div className={`text-${msg.tone}`}>{msg.text}</div>}
        {msg?.move?.address && (
          <div className="text-warning">The device moves to <a href={`http://${msg.move.address}/`}>http://{msg.move.address}</a>: open it and press Keep within a minute.</div>
        )}
        {msg?.move?.unknown && <div className="text-warning">This page loses the device; its new address is on the display (About). Open it there and press Keep within a minute.</div>}
      </div>
      <button type="button" className="btn btn-primary btn-sm" disabled={busy} onClick={onClick}>{busy ? "Applying…" : label}</button>
    </div>
  );
  return { run, view };
}

function EthernetCard({ cfg, iface, ifaces, onSaved }) {
  const [d, setD] = useState(() => ipDraft(cfg.ethernet));
  useEffect(() => setD(ipDraft(cfg.ethernet)), [cfg.ethernet]);
  const a = useApply(onSaved);
  const go = () => {
    const next = ipPayload(d);
    a.run({ ethernet: next }, ipProblem(d, "Ethernet"), moves(window.location.hostname, ifaces, "eth0", next, cfg.ethernet.mode === "dhcp"));
  };
  const now = iface?.ipv4?.[0];
  return (
    <Card title="Ethernet" state={ethState(iface)} footer={a.view("Apply", go)}>
      <div className="fs-5 fw-semibold mb-2">{now ? now.address : "–"}{now && <span className="small text-secondary fw-normal"> / {now.netmask}</span>}</div>
      <IpFields d={d} set={setD} id="eth" />
    </Card>
  );
}

function ScanList({ onPick }) {
  const [res, setRes] = useState(null);
  const [busy, setBusy] = useState(false);
  async function scan() {
    setBusy(true);
    try { setRes(await scanWifi()); } catch (e) { setRes({ networks: [], error: e.message }); } finally { setBusy(false); }
  }
  useEffect(() => { scan(); }, []);
  return (
    <div className="mb-2">
      <div className="d-flex justify-content-between align-items-center small mb-1">
        <span className="text-secondary">Networks in reach</span>
        <button type="button" className="btn btn-link btn-sm p-0" disabled={busy} onClick={scan}>{busy ? "Searching…" : "Search again"}</button>
      </div>
      {res?.error && <div className="small text-warning">{res.error}</div>}
      <div className="list-group list-group-flush border rounded" style={{ maxHeight: 180, overflowY: "auto" }}>
        {(res?.networks || []).map((n) => (
          <button key={n.ssid} type="button" disabled={!joinable(n)} onClick={() => onPick(n)}
            className="list-group-item list-group-item-action d-flex justify-content-between align-items-center py-1 small">
            <span>{n.ssid}</span>
            <span className="text-secondary">{SECURITY[n.security]} <span title={`${n.signal} dBm`}>{"▂▄▆█".slice(0, Math.max(1, bars(n.signal)))}</span></span>
          </button>
        ))}
        {res && !res.error && !res.networks.length && <div className="list-group-item small text-secondary">No networks found.</div>}
        {!res && <div className="list-group-item small text-secondary">Searching…</div>}
      </div>
    </div>
  );
}

function WifiCard({ cfg, status, ifaces, onSaved }) {
  const w = cfg.wifi;
  const init = () => ({ role: w.role, country: w.country, ssid: w.client.ssid, security: w.client.security, hidden: w.client.hidden,
                        password: "", ip: ipDraft(w.client), apSsid: w.hotspot.ssid, apPassword: "", channel: w.hotspot.channel });
  const [d, setD] = useState(init);
  useEffect(() => setD(init()), [cfg.wifi]);   // eslint-disable-line react-hooks/exhaustive-deps
  const set = (k, v) => setD((x) => ({ ...x, [k]: v }));
  const a = useApply(onSaved);
  const savedPw = d.ssid === w.client.ssid && w.client.passwordSet;
  const go = () => {
    const part = { wifi: { role: d.role, country: d.country } };
    let problem = "";
    if (d.role === "client") {
      part.wifi.client = { ssid: d.ssid, security: d.security, hidden: d.hidden, password: d.password, ...ipPayload(d.ip) };
      problem = !d.ssid ? "Wi-Fi: choose a network." : d.security !== "open" && !d.password && !savedPw ? `Wi-Fi: enter the password of ${d.ssid}.` : ipProblem(d.ip, "Wi-Fi");
    }
    if (d.role === "hotspot") {
      part.wifi.hotspot = { ssid: d.apSsid, password: d.apPassword, channel: Number(d.channel) };
      problem = !d.apPassword && !w.hotspot.passwordSet ? "Hotspot: set a password (8 to 63 characters)." : "";
    }
    const next = d.role === "off" ? { off: true } : d.role === "hotspot" ? { hotspot: true } : ipPayload(d.ip);
    a.run(part, problem, moves(window.location.hostname, ifaces, "wlan0", next, w.client.mode === "dhcp" && w.role === "client"));
  };
  return (
    <Card title="Wi-Fi" state={wifiState(status)} footer={a.view(d.role === "client" ? "Connect" : "Apply", go)}>
      <Row label="Use">
        <Seg label="Wi-Fi use" value={d.role} onChange={(v) => set("role", v)} options={[["off", "Off"], ["client", "Join a network"], ["hotspot", "Hotspot"]]} />
      </Row>
      {d.role === "client" && (
        <>
          <ScanList onPick={(n) => setD((x) => ({ ...x, ssid: n.ssid, security: n.security === "open" ? "open" : "wpa2", password: "", hidden: false }))} />
          <Row label="Network name"><input className="form-control form-control-sm" value={d.ssid} maxLength={32} onChange={(e) => set("ssid", e.target.value)} /></Row>
          <Row label="Security">
            <Seg label="Security" value={d.security} onChange={(v) => set("security", v)} options={[["wpa2", "WPA2"], ["open", "Open"]]} />
          </Row>
          {d.security !== "open" && (
            <Row label="Password">
              <input type="password" className="form-control form-control-sm" value={d.password} maxLength={64} autoComplete="new-password"
                placeholder={savedPw ? "saved; leave empty to keep it" : "8 to 63 characters"} onChange={(e) => set("password", e.target.value)} />
            </Row>
          )}
          <Row label="">
            <div className="form-check small">
              <input className="form-check-input" type="checkbox" id="wifi-hidden" checked={d.hidden} onChange={(e) => set("hidden", e.target.checked)} />
              <label className="form-check-label" htmlFor="wifi-hidden">Hidden network (not in the list)</label>
            </div>
          </Row>
          <IpFields d={d.ip} set={(ip) => set("ip", ip)} id="wifi" />
        </>
      )}
      {d.role === "hotspot" && (
        <>
          <Row label="Network name"><input className="form-control form-control-sm" value={d.apSsid} maxLength={32} onChange={(e) => set("apSsid", e.target.value)} /></Row>
          <Row label="Password">
            <input type="password" className="form-control form-control-sm" value={d.apPassword} maxLength={63} autoComplete="new-password"
              placeholder={w.hotspot.passwordSet ? "saved; leave empty to keep it" : "8 to 63 characters"} onChange={(e) => set("apPassword", e.target.value)} />
          </Row>
          <Row label="Channel">
            <select className="form-select form-select-sm" value={d.channel} onChange={(e) => set("channel", e.target.value)}>
              {Array.from({ length: 13 }, (_, i) => <option key={i + 1} value={i + 1}>{i + 1}</option>)}
            </select>
          </Row>
          <div className="small text-secondary mb-2">Phones and laptops that join get an address from the device and reach this page at http://192.168.50.1.</div>
        </>
      )}
      {d.role !== "off" && (
        <Row label="Country" hint="Sets the channels and power allowed there.">
          <select className="form-select form-select-sm" value={d.country} onChange={(e) => set("country", e.target.value)}>
            {!COUNTRIES.some(([c]) => c === d.country) && <option value={d.country}>{d.country}</option>}
            {COUNTRIES.map(([c, n]) => <option key={c} value={c}>{n}</option>)}
          </select>
        </Row>
      )}
    </Card>
  );
}

function CanCard({ status }) {
  const can = status?.can || [];
  return (
    <Card title="CAN" state={can.length ? { text: can.map((c) => `${c.name} ${c.state}`).join(", "), tone: "secondary" } : { text: "no CAN board found", tone: "warning" }}>
      <div className="small text-secondary">CAN settings (bit rate, CAN board) come in a later version.</div>
    </Card>
  );
}

function GeneralCard({ cfg, onSaved }) {
  const [name, setName] = useState(cfg.hostname);
  useEffect(() => setName(cfg.hostname), [cfg.hostname]);
  const a = useApply(onSaved);
  const go = () => a.run({ hostname: name.trim() }, /^[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?$/.test(name.trim()) ? "" : "The device name can have letters, digits and dashes (not first or last).");
  return (
    <Card title="General" footer={a.view("Apply", go)}>
      <Row label="Device name" hint="How the device shows up on the network."><input className="form-control form-control-sm" value={name} maxLength={63} onChange={(e) => setName(e.target.value)} /></Row>
      <Row label="Preferred"><span className="small">Ethernet first, then Wi-Fi</span></Row>
    </Card>
  );
}

export default function NetworkSettings() {
  const [cfg, setCfg] = useState(null);
  const [err, setErr] = useState(null);
  useEffect(() => {
    const load = () => getNetConfig().then(setCfg, setErr);
    load();
    window.addEventListener(NET_CHANGED, load);          // kept or undone in the banner
    return () => window.removeEventListener(NET_CHANGED, load);
  }, []);
  const status = usePoll(getNetStatus, 3000).data;
  const net = usePoll(getNetwork, 5000).data;
  if (!cfg) return err ? <div className="alert alert-warning mt-3">The device does not answer: {err.message}</div> : <div className="text-secondary small mt-3">Loading…</div>;
  const ifaces = net?.interfaces;
  return (
    <div className="row g-3 mt-0">
      <div className="col-12 col-xl-6"><EthernetCard cfg={cfg} iface={ifaces?.find((i) => i.name === "eth0")} ifaces={ifaces} onSaved={setCfg} /></div>
      <div className="col-12 col-xl-6"><WifiCard cfg={cfg} status={status} ifaces={ifaces} onSaved={setCfg} /></div>
      <div className="col-12 col-xl-6"><CanCard status={status} /></div>
      <div className="col-12 col-xl-6"><GeneralCard cfg={cfg} onSaved={setCfg} /></div>
    </div>
  );
}
