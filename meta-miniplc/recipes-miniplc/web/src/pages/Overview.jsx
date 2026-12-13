import { Fragment, useEffect, useRef, useState } from "react";
import { useSystemStatus } from "../hooks/useSystemStatus.js";
import { usePoll } from "../hooks/usePoll.js";
import { getMasterConfig, getMasterStatus } from "../api/modbus.js";
import { getStatus as getPlcStatus } from "../api/plc.js";
import { getDlmsConfig, getDlmsStatus } from "../api/dlms.js";
import { isModbusConfigured, isDlmsConfigured } from "../domain/protocols.js";
import { getMqttStatus, getSparkplugStatus } from "../api/mqtt.js";
import { mqttBadge, spbBadge } from "../domain/mqtt.js";
import { getTimezone, fmtInZone, zoneOffsetLabel } from "../api/timezone.js";
import { formatUptime } from "../domain/sysmap.js";
import { getNetwork, getHealth } from "../api/network.js";
import { getAbout } from "../api/system.js";

/*
 * Overview --- "Command Center" dashboard.
 *
 * LIVE data (from the SYS register pool via useSystemStatus): CPU temperature,
 * uptime, and the LIVE/STALE/DEMO freshness pill.
 *
 * The device card is LIVE (GET /api/system/about, as on the About page). The blocks
 * below (CPU load / memory gauges, protocol status, fieldbus interfaces) have no backend feed yet. They render
 * representative PLACEHOLDER values so the layout is complete; wiring each to a
 * real endpoint later is a data-only swap (replace the const with a hook).
 *
 * The network interfaces are LIVE (GET /api/system/network, polled every 10 s),
 * and so are the CPU load and memory gauges (GET /api/system/health, every 2 s).
 */

// ---- static placeholders (pending firmware / API) ------------------------

// Modbus, DLMS, MQTT and PLC tiles are LIVE (see useProtocolTiles below). OPC UA
// remains a placeholder until it has a status feed.
const PLACEHOLDER_PROTOCOLS = [
  { name: "OPC UA", state: "warn", detail: "Idle" },
];

const FIELDBUS = [
  {
    name: "Serial 1", type: "RS-232", state: "ok", statusText: "Up", bound: "",
    rows: [["Baud", "115200"], ["Frame", "8 / None / 1"], ["Flow", "None"]],
  },
  {
    name: "Serial 2", type: "RS-485", state: "ok", tag: { text: "2-Wire", kind: "sta" }, bound: "Modbus RTU",
    rows: [["Baud", "9600"], ["Frame", "8 / Even / 1"], ["Termination", "On (120\u03A9)"]],
  },
  {
    name: "CAN 1", type: "CAN 2.0B", state: "ok", statusText: "Up", bound: "",
    rows: [["Bitrate", "250 kbit/s"], ["Mode", "Normal"], ["Bus Load", "12%"]],
  },
];

const STALE_AFTER_MS = 5000;

// Live protocol tiles: a protocol appears only once configured, and its dot
// follows the master's real state (connected / disconnected / disabled).
function masterTile(name, cfg, status, noun) {
  const n = cfg.reads?.length ?? 0;
  const what = `${n} ${noun}${n === 1 ? "" : "s"}`;
  if (status?.connected) return { name, state: "ok", detail: `Connected \u00B7 ${what}` };
  if (status?.enabled && status.pollerRunning === false)
    return { name, state: "warn", detail: "Poller not running" };
  if (status?.enabled)   return { name, state: "warn", detail: "Disconnected" };
  return { name, state: "off", detail: `Disabled \u00B7 ${what}` };
}

function plcTile(s) {
  const name = "PLC";
  if (!s) return { name, state: "off", detail: "No answer" };
  if (!s.runtime) return { name, state: "warn", detail: "Not running" };
  if (s.state === "run") return { name, state: "ok", detail: `Run · cycle ${s.cycleUs / 1000} ms` };
  if (s.state === "fault") return { name, state: "err", detail: "Fault" };
  return { name, state: "off", detail: "Stopped" };
}

// JSON and Sparkplug B: a tile each once switched on; the dot follows its broker.
function mqttTile(st) {
  const b = mqttBadge(st);
  const n = (st.rules || []).filter((r) => r.enabled).length;
  const wait = st.buffered ? ` \u00B7 ${st.buffered} waiting` : "";
  return { name: "MQTT JSON", state: b.dot, detail: st.state === "connected" ? `Connected \u00B7 ${n} rule${n === 1 ? "" : "s"}${wait}` : b.text + wait };
}
function spbTile(st) {
  const b = spbBadge(st);
  const wait = st.buffered ? ` \u00B7 ${st.buffered} waiting` : "";
  return { name: "Sparkplug B", state: b.dot, detail: st.state === "online" ? `Online \u00B7 ${st.metrics} metrics${wait}` : b.text + wait };
}

function useProtocolTiles() {
  const [mb, setMb] = useState(null);
  const [dl, setDl] = useState(null);
  useEffect(() => {
    let alive = true;
    getMasterConfig().then(({ config }) => alive && setMb(config));
    getDlmsConfig().then(({ config }) => alive && setDl(config));
    return () => { alive = false; };
  }, []);
  const mbOn = isModbusConfigured(mb);
  const dlOn = isDlmsConfigured(dl);
  const mbSt = usePoll(() => (mbOn ? getMasterStatus() : Promise.resolve(null)), 2000, [mbOn]);
  const dlSt = usePoll(() => (dlOn ? getDlmsStatus() : Promise.resolve(null)), 2000, [dlOn]);
  const plc = usePoll(getPlcStatus, 2000);
  const mq = usePoll(getMqttStatus, 2000);
  const sp = usePoll(getSparkplugStatus, 2000);
  const tiles = [];
  if (mbOn) tiles.push(masterTile(mb.connection.transport === "rtu" ? "Modbus RTU" : "Modbus TCP", mb, mbSt.data?.status, "read"));
  if (dlOn) tiles.push(masterTile("DLMS / COSEM", dl, dlSt.data?.status, "reading"));
  if (!mq.error && mq.data?.enabled) tiles.push(mqttTile(mq.data));
  if (!sp.error && sp.data?.enabled) tiles.push(spbTile(sp.data));
  tiles.push(plcTile(plc.error ? null : plc.data));
  return tiles;
}

// One panel per interface the device really has. Address, link and route come
// from the device; nothing is filled in when it is unknown.
const IFACE_LABEL = { ethernet: "Ethernet", wireless: "Wireless" };
function ifaceItem(i) {
  const up = i.carrier === true || (i.carrier == null && i.state === "up");
  const addr = i.ipv4[0];
  const state = !up ? "off" : addr ? "ok" : "warn";
  let statusText = !up ? (i.kind === "wireless" ? "Not connected" : "No cable") : addr ? "Up" : "No address";
  if (up && i.speedMbit) statusText += ` \u00B7 ${i.speedMbit} Mbit/s`;
  const rows = [
    ["IP Address", addr ? addr.address : "\u2014"],
    ["Netmask", addr ? addr.netmask : "\u2014"],
    ["Gateway", i.gateway || "\u2014"],
  ];
  for (const extra of i.ipv4.slice(1)) rows.push(["Also", `${extra.address}/${extra.prefix}`]);
  if (i.config) rows.push(["Address", i.config === "dhcp" ? "Automatic" : i.config === "static" ? "Fixed" : i.config === "hotspot" ? "Hotspot" : i.config]);
  rows.push(["MAC", i.mac || "\u2014"]);
  return { name: i.name, type: IFACE_LABEL[i.kind] || i.kind, state, statusText, rows };
}

const tempPct = (c) => Math.max(0, Math.min(100, (c / 85) * 100));
const tempColor = (c) =>
  c >= 75 ? "var(--mdcu-danger)" : c >= 60 ? "var(--mdcu-warning)" : "var(--mdcu-primary)";

function Dot({ state }) {
  return <span className={`ov-dot ov-${state}`} />;
}

function Gauge({ label, value, unit, pct, color, title }) {
  return (
    <div className="ov-gauge" title={title}>
      <div className="ov-ring" style={{ "--p": `${pct}%`, "--gc": color }}>
        <div className="ov-ring-in">
          <b>{value}</b>
          <span>{unit}</span>
        </div>
      </div>
      <div className="ov-gauge-label">{label}</div>
    </div>
  );
}

function Iface({ item }) {
  return (
    <div className="ov-iface">
      <div className="ov-iface-head">
        <Dot state={item.state} />
        <div>
          <div className="ov-iface-name">{item.name}</div>
          <div className="ov-iface-type">{item.type}</div>
        </div>
        {item.tag ? (
          <span className={`ov-mode ov-mode-${item.tag.kind}`}>{item.tag.text}</span>
        ) : (
          <span className="ov-iface-status">
            <Dot state={item.state} />
            {item.statusText}
          </span>
        )}
      </div>
      <dl className="ov-net">
        {item.rows.map(([k, v]) => (
          <Fragment key={k}>
            <dt>{k}</dt>
            <dd>{v}</dd>
          </Fragment>
        ))}
      </dl>
      {item.bound !== undefined && (
        <div className="ov-bound">
          Bound to <b>{item.bound || "\u2014"}</b>
          {item.bound ? "" : " (free)"}
        </div>
      )}
    </div>
  );
}

export default function Overview() {
  const { status, source } = useSystemStatus(2000);
  const protocols = [...useProtocolTiles(), ...PLACEHOLDER_PROTOCOLS];
  const net = usePoll(getNetwork, 10000);
  const health = usePoll(getHealth, 2000);
  const about = usePoll(getAbout, 60000).data;
  // Gauge values only while the device answers; "--" rather than an old number.
  const hl = health.error ? null : health.data;
  const loadPct = hl?.cpuPct ?? null;
  const memPct = hl?.memUsedPct ?? null;
  const memTitle = hl?.memTotalKb != null
    ? `${Math.round((hl.memTotalKb - hl.memAvailableKb) / 1024)} of ${Math.round(hl.memTotalKb / 1024)} MB in use` : undefined;
  const [lastUpdate, setLastUpdate] = useState(null);
  const [now, setNow] = useState(Date.now());
  const lastHb = useRef(null);

  // Device time zone (Settings > Time Zone), fetched once; local time falls
  // back to UTC until it arrives or if the endpoint is unreachable.
  const [tz, setTz] = useState("UTC");
  useEffect(() => {
    let alive = true;
    getTimezone().then((t) => { if (alive) setTz(t.timezone || "UTC"); });
    return () => { alive = false; };
  }, []);

  // Mark a fresh sample whenever the heartbeat advances.
  useEffect(() => {
    if (status && status.heartbeat !== lastHb.current) {
      lastHb.current = status.heartbeat;
      setLastUpdate(Date.now());
    }
  }, [status]);

  // 1 Hz ticker so "updated Xs ago" and STALE detection stay current.
  useEffect(() => {
    const id = setInterval(() => setNow(Date.now()), 1000);
    return () => clearInterval(id);
  }, []);

  const agoMs = lastUpdate ? now - lastUpdate : null;
  let pill;
  if (source === "demo") pill = { state: "demo", text: "DEMO", icon: "bi-cone-striped" };
  else if (agoMs != null && agoMs > STALE_AFTER_MS)
    pill = { state: "stale", text: "STALE", icon: "bi-exclamation-triangle" };
  else if (source === "live") pill = { state: "live", text: "LIVE", icon: "bi-broadcast" };
  else pill = { state: "demo", text: "\u2026", icon: "bi-hourglass-split" };

  const agoText =
    lastUpdate != null ? `updated ${Math.round(agoMs / 1000)}s ago` : "connecting\u2026";

  // Device RTC: the pool epoch sampled at `lastUpdate`, advanced by the browser
  // clock in between 2 s polls so the seconds tick smoothly. A pre-2001 value
  // means the clock was never set -> show "--" rather than a bogus date.
  const rtcSec = status?.epoch && status.epoch > 1000000000 && lastUpdate
    ? status.epoch + Math.max(0, Math.floor((now - lastUpdate) / 1000)) : null;
  const rtc = rtcSec ? fmtInZone(rtcSec, tz) : null;

  const temp = status?.cpuTempC;
  const tempVal = temp != null ? `${Math.round(temp)}\u00B0` : "--";

  return (
    <>
      <div className="d-flex align-items-center justify-content-between mb-3">
        <p className="text-secondary mb-0">System overview &amp; interface status.</p>
        <div className="d-flex align-items-center gap-2">
          {rtc && (
            <span className="ov-clock" title={`Device time · ${tz} (${zoneOffsetLabel(tz)})`}>
              <i className="bi bi-clock me-1" />
              <span className="font-monospace">{rtc.date} {rtc.time}</span>
              <span className="text-secondary small ms-1">{zoneOffsetLabel(tz)}</span>
            </span>
          )}
          <span className="ov-updated">{agoText}</span>
          <span className={`mdcu-pill mdcu-pill-${pill.state}`}>
            <i className={`bi ${pill.icon} me-1`} />
            {pill.text}
          </span>
        </div>
      </div>

      <div className="ov-hero">
        <div className="ov-device">
          <div className="ov-device-head">
            <span className="ov-device-ic">
              <i className="bi bi-hdd-rack" />
            </span>
            <div>
              <div className="ov-device-title">{about?.product || "Device"}</div>
              <div className="ov-device-sub">{about?.tagline || "Flexible data collector and controller"}</div>
            </div>
          </div>
          <dl className="ov-kv">
            <dt>Model</dt>
            <dd>{about?.model ? `${about.model}${about.hwRev ? ` rev ${about.hwRev}` : ""}` : "--"}</dd>
            <dt>Version</dt>
            <dd>{about?.version || "--"}</dd>
            <dt>Network</dt>
            <dd>{about?.ip || "--"}</dd>
            <dt>Serial</dt>
            <dd>{about?.serial || "--"}</dd>
            <dt>Uptime</dt>
            <dd>{status ? formatUptime(status.uptimeSec) : "--"}</dd>
          </dl>
        </div>

        <div className="mdcu-card">
          <div className="mdcu-stat-label">Health</div>
          <div className="ov-gauges">
            <Gauge
              label="CPU Load"
              value={loadPct != null ? `${loadPct}%` : "--"}
              unit="LOAD"
              pct={loadPct ?? 0}
              color={loadPct >= 90 ? "var(--mdcu-danger)" : loadPct >= 75 ? "var(--mdcu-warning)" : "var(--mdcu-primary)"}
            />
          </div>
        </div>

        <div className="mdcu-card">
          <div className="mdcu-stat-label">Thermal</div>
          <div className="ov-gauges">
            <Gauge
              label="CPU Temp"
              value={tempVal}
              unit="TEMP"
              pct={temp != null ? tempPct(temp) : 0}
              color={tempColor(temp ?? 0)}
            />
          </div>
        </div>

        <div className="mdcu-card">
          <div className="mdcu-stat-label">Memory</div>
          <div className="ov-gauges">
            <Gauge
              label="Memory"
              value={memPct != null ? `${memPct}%` : "--"}
              unit="RAM"
              pct={memPct ?? 0}
              color={memPct >= 90 ? "var(--mdcu-danger)" : "#7a63e0"}
              title={memTitle}
            />
          </div>
        </div>
      </div>

      <div className="mdcu-card mt-3">
        <div className="mdcu-stat-label">
          Protocol Status <span className="ov-count">&middot; {protocols.length} configured</span>
        </div>
        {protocols.length ? (
          <div className="ov-proto">
            {protocols.map((p) => (
              <div className="ov-ptile" key={p.name}>
                {p.name}
                <div className="ov-ptile-st">
                  <Dot state={p.state} />
                  {p.detail}
                </div>
              </div>
            ))}
          </div>
        ) : (
          <div className="text-secondary small py-3">
            No protocols enabled &mdash; turn one on in Configuration.
          </div>
        )}
      </div>

      <div className="mdcu-card mt-3">
        <div className="mdcu-stat-label">Network / Uplink Interfaces</div>
        <div className="ov-ifaces">
          {net.data?.interfaces.map((i) => (
            <Iface key={i.name} item={ifaceItem(i)} />
          ))}
        </div>
        {net.data ? (
          <div className="ov-common">
            <span>
              <b>Default Route</b>
              {net.data.defaultRoute
                ? `${net.data.defaultRoute.interface} \u00B7 ${net.data.defaultRoute.gateway}`
                : "None"}
            </span>
            <span>
              <b>DNS Servers</b>
              {net.data.dns.length ? net.data.dns.join(", ") : "None"}
            </span>
            <span>
              <b>Host Name</b>
              {net.data.hostname || "\u2014"}
            </span>
          </div>
        ) : (
          <div className="text-secondary small py-3">
            {net.error ? "The device did not answer \u2014 network details unavailable." : "Loading\u2026"}
          </div>
        )}
      </div>

      <div className="mdcu-card mt-3">
        <div className="mdcu-stat-label">Fieldbus / Industrial Bus Interfaces</div>
        <div className="ov-ifaces">
          {FIELDBUS.map((i) => (
            <Iface key={i.name} item={i} />
          ))}
        </div>
      </div>
    </>
  );
}
