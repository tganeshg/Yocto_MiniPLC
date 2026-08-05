/*
 * Settings --- general system settings. First section: Time & NTP.
 *
 * The nav model earmarks Settings for "network / RTC clock, ...". This page is
 * section-based (like Status) so future settings (network, hostname, ...) drop
 * in as more cards.
 *
 * Time & NTP: configure chronyd on the device --- enable/disable, the NTP
 * server list, and how often to sync. The live device clock (decoded from
 * sys.epoch) is shown up top so a wrong RTC is obvious at a glance, which is
 * exactly what NTP fixes.
 *
 * MOCK stage: config + status come from the api/ntp.js demo fallback (the
 * firmware endpoints aren't built yet), badged "demo". The device clock is
 * already live. Wiring the rest live is a data-only swap once Stage C lands.
 */
import { useEffect, useState } from "react";
import { getRegs } from "../api/regs.js";
import { usePoll } from "../hooks/usePoll.js";
import {
  getNtpConfig, saveNtpConfig, getNtpStatus, syncNtpNow, SYNC_INTERVALS,
} from "../api/ntp.js";

const MAX_SERVERS = 4;

// ---- helpers --------------------------------------------------------------
// Device wall-clock from SYS reg 4..5 (u32, low word first --- see mdcu_regmap.h).
function sysEpochSec(regs) {
  if (!regs || !Array.isArray(regs.values) || regs.values.length < 2) return null;
  const lo = regs.values[0] & 0xffff;
  const hi = regs.values[1] & 0xffff;
  const sec = hi * 65536 + lo;
  return sec > 0 ? sec : null;
}

function fmtClock(epochSec) {
  if (!epochSec) return { date: "\u2014", time: "\u2014", suspect: false };
  const d = new Date(epochSec * 1000);
  const pad = (n) => String(n).padStart(2, "0");
  const date = `${d.getUTCFullYear()}-${pad(d.getUTCMonth() + 1)}-${pad(d.getUTCDate())}`;
  const time = `${pad(d.getUTCHours())}:${pad(d.getUTCMinutes())}:${pad(d.getUTCSeconds())} UTC`;
  // A year before 2020 almost certainly means the RTC was never set.
  const suspect = d.getUTCFullYear() < 2020;
  return { date, time, suspect };
}

function fmtOffset(sec) {
  if (!Number.isFinite(sec)) return "\u2014";
  const ms = sec * 1000;
  if (Math.abs(ms) < 1000) return `${ms.toFixed(1)} ms`;
  return `${sec.toFixed(3)} s`;
}

function relTime(epochSec, nowSec) {
  if (!epochSec) return "never";
  const now = Number.isFinite(nowSec) && nowSec > 0 ? nowSec : Math.floor(Date.now() / 1000);
  const diff = now - epochSec;
  if (diff < 0) return "just now";
  if (diff < 60) return `${diff}s ago`;
  if (diff < 3600) return `${Math.floor(diff / 60)}m ago`;
  return `${Math.floor(diff / 3600)}h ago`;
}

function Field({ label, hint, children }) {
  return (
    <div className="mb-3">
      <label className="form-label small mb-1">
        {label}{hint && <span className="text-secondary ms-1">({hint})</span>}
      </label>
      {children}
    </div>
  );
}

// ---- live device clock card ----------------------------------------------
function DeviceClockCard({ epochSec }) {
  const c = fmtClock(epochSec);
  return (
    <div className="mdcu-card h-100">
      <div className="d-flex align-items-center gap-2 mb-3">
        <i className="bi bi-clock-history" />
        <div className="mdcu-stat-label mb-0">Device Clock</div>
      </div>
      <div className="display-6 font-monospace">{c.time}</div>
      <div className="text-secondary">{c.date}</div>
      {c.suspect && (
        <div className="alert alert-warning py-2 px-3 small mb-0 mt-3">
          <i className="bi bi-exclamation-triangle me-1" />
          Clock looks unset (pre-2020). Enable NTP below to correct it.
        </div>
      )}
    </div>
  );
}

// ---- NTP sync status card -------------------------------------------------
function NtpStatusCard({ status, deviceEpoch, onSync, syncing }) {
  const badge = status.synchronized
    ? { cls: "success", text: "Synchronized" }
    : { cls: "warning", text: "Not synced" };
  return (
    <div className="mdcu-card h-100">
      <div className="d-flex align-items-center justify-content-between mb-3">
        <div className="d-flex align-items-center gap-2">
          <i className="bi bi-broadcast" />
          <div className="mdcu-stat-label mb-0">Sync Status</div>
        </div>
        <span className={`badge text-bg-${badge.cls}`}>{badge.text}</span>
      </div>
      <div className="row g-2 mb-3">
        {[
          ["Source", status.server || "\u2014"],
          ["Stratum", status.stratum || "\u2014"],
          ["Offset", fmtOffset(status.offsetSec)],
          ["Last sync", relTime(status.lastSyncSec, deviceEpoch)],
        ].map(([k, v]) => (
          <div className="col-6" key={k}>
            <div className="border rounded p-2 h-100">
              <div className="text-secondary small">{k}</div>
              <div className="fw-semibold text-truncate" title={String(v)}>{v}</div>
            </div>
          </div>
        ))}
      </div>
      <button className="btn btn-outline-primary btn-sm" onClick={onSync} disabled={syncing}>
        {syncing && <span className="spinner-border spinner-border-sm me-1" role="status" />}
        <i className="bi bi-arrow-repeat me-1" />Sync now
      </button>
    </div>
  );
}

// ---- Time & NTP section ---------------------------------------------------
function TimeNtpSection({ deviceEpoch }) {
  const [cfg, setCfg] = useState(null);       // { enabled, servers[], syncIntervalSec }
  const [source, setSource] = useState("");
  const [dirty, setDirty] = useState(false);
  const [saving, setSaving] = useState(false);
  const [saveErr, setSaveErr] = useState("");
  const [syncing, setSyncing] = useState(false);

  const load = () => {
    getNtpConfig().then(({ config, source }) => { setCfg(config); setSource(source); setDirty(false); setSaveErr(""); });
  };
  useEffect(load, []);

  const statusPoll = usePoll(getNtpStatus, 3000);
  const status = statusPoll.data?.status ?? { synchronized: false, server: "", stratum: 0, offsetSec: 0, lastSyncSec: 0 };

  if (!cfg) {
    return (
      <div className="mdcu-card d-flex align-items-center gap-2">
        <div className="spinner-border spinner-border-sm text-secondary" role="status" />
        <span className="text-secondary small">Loading time settings…</span>
      </div>
    );
  }

  const set = (patch) => { setCfg((c) => ({ ...c, ...patch })); setDirty(true); };
  const setServer = (i, v) => set({ servers: cfg.servers.map((s, j) => (j === i ? v : s)) });
  const addServer = () => set({ servers: [...cfg.servers, ""] });
  const removeServer = (i) => set({ servers: cfg.servers.filter((_, j) => j !== i) });

  const onSave = async () => {
    setSaving(true); setSaveErr("");
    try { await saveNtpConfig(cfg); setDirty(false); }
    catch (e) { setSaveErr(e.message || "Save failed"); }
    finally { setSaving(false); }
  };

  const onSync = async () => {
    setSyncing(true);
    try { await syncNtpNow(); } catch { /* surfaced via status */ }
    finally { setSyncing(false); }
  };

  const noServers = cfg.servers.filter((s) => s.trim()).length === 0;

  return (
    <div className="row g-3">
      <div className="col-12 col-lg-7">
        <div className="mdcu-card h-100">
          <div className="d-flex align-items-center justify-content-between mb-3">
            <div className="d-flex align-items-center gap-2">
              <i className="bi bi-hourglass-split" />
              <div className="mdcu-stat-label mb-0">Time &amp; NTP</div>
              {source === "demo" && <span className="badge text-bg-secondary">demo</span>}
            </div>
            <div className="form-check form-switch mb-0">
              <input className="form-check-input" type="checkbox" role="switch" id="ntpEnabled"
                checked={cfg.enabled} onChange={(e) => set({ enabled: e.target.checked })} />
              <label className="form-check-label small" htmlFor="ntpEnabled">Enabled</label>
            </div>
          </div>

          <Field label="NTP Servers" hint="host or IP, in priority order">
            {cfg.servers.map((s, i) => (
              <div className="input-group input-group-sm mb-2" key={i}>
                <span className="input-group-text">{i + 1}</span>
                <input className="form-control" type="text" placeholder="pool.ntp.org"
                  value={s} onChange={(e) => setServer(i, e.target.value)} />
                <button className="btn btn-outline-secondary" type="button"
                  onClick={() => removeServer(i)} disabled={cfg.servers.length <= 1}
                  title="Remove"><i className="bi bi-trash" /></button>
              </div>
            ))}
            {cfg.servers.length < MAX_SERVERS && (
              <button className="btn btn-outline-secondary btn-sm" type="button" onClick={addServer}>
                <i className="bi bi-plus-lg me-1" />Add server
              </button>
            )}
          </Field>

          <Field label="Sync Interval" hint="how often to poll the server">
            <select className="form-select form-select-sm" style={{ maxWidth: "16rem" }}
              value={cfg.syncIntervalSec}
              onChange={(e) => set({ syncIntervalSec: Number(e.target.value) })}>
              {SYNC_INTERVALS.map((o) => <option key={o.sec} value={o.sec}>{o.label}</option>)}
            </select>
          </Field>

          <div className="d-flex align-items-center gap-2 mt-2">
            <button className="btn btn-primary btn-sm" disabled={!dirty || saving || noServers} onClick={onSave}>
              {saving && <span className="spinner-border spinner-border-sm me-1" role="status" />}
              Save &amp; Apply
            </button>
            <button className="btn btn-outline-secondary btn-sm" disabled={saving} onClick={load}>Reload</button>
            {dirty && !saving && !noServers && <span className="text-warning small ms-1">Unsaved changes</span>}
            {noServers && <span className="text-danger small ms-1">At least one server required</span>}
          </div>
          {saveErr && (
            <div className="alert alert-danger py-2 px-3 small mb-0 mt-2">
              <i className="bi bi-exclamation-triangle me-1" />{saveErr}
            </div>
          )}
        </div>
      </div>

      <div className="col-12 col-lg-5">
        <NtpStatusCard status={status} deviceEpoch={deviceEpoch} onSync={onSync} syncing={syncing} />
      </div>
    </div>
  );
}

// ---- page -----------------------------------------------------------------
export default function Settings() {
  const sysPoll = usePoll(() => getRegs(4, 2), 1000);
  const deviceEpoch = sysEpochSec(sysPoll.data);

  return (
    <>
      <div className="d-flex align-items-center justify-content-between">
        <div>
          <h5 className="mb-1">Settings</h5>
          <div className="text-secondary small">System time synchronisation and general device settings.</div>
        </div>
      </div>

      <div className="row g-3 mt-1">
        <div className="col-12 col-lg-5">
          <DeviceClockCard epochSec={deviceEpoch} />
        </div>
      </div>

      <div className="mt-3">
        <TimeNtpSection deviceEpoch={deviceEpoch} />
      </div>
    </>
  );
}
