/* Runtime --- state, timing and stored versions of the program on the device. */

const ms = (us) => (us == null ? "—" : us >= 1000 ? `${(us / 1000).toFixed(2)} ms` : `${us} µs`);
const LABEL = ["< 0.1", "0.1–0.2", "0.2–0.3", "0.3–0.5", "0.5–1", "1–2", "2–5", "> 5"];
const when = (t) => (t ? new Date(t * 1000).toLocaleString() : "");

function Stat({ label, value, hint, warn }) {
  return (
    <div className={`plc-stat${warn ? " is-warn" : ""}`} title={hint}>
      <div className="plc-statlabel">{label}</div><div className="plc-statvalue">{value}</div>
    </div>
  );
}

export default function Runtime({ status, versions, onCommand, onRollback, onOpen, busy }) {
  if (!status) return <div className="plc-pane text-secondary small">Loading…</div>;
  if (!status.runtime) return <div className="plc-pane"><div className="alert alert-danger mb-0"><i className="bi bi-exclamation-triangle me-1" />The PLC runtime is not running on the device.</div></div>;
  const total = status.lateHist.reduce((a, b) => a + b, 0) || 1;
  return (
    <div className="plc-pane">
      {status.fault && (
        <div className="alert alert-danger d-flex flex-wrap align-items-center gap-2">
          <span><i className="bi bi-exclamation-octagon me-1" /><b>Fault:</b> {status.fault.text}
            {status.fault.prog && <> in <span className="font-monospace">{status.fault.prog}</span>, line {status.fault.line}</>}. The outputs are in their safe state.</span>
          <button type="button" className="btn btn-danger btn-sm ms-auto" disabled={busy} onClick={() => onCommand("reset")}>Reset fault</button>
        </div>
      )}
      <div className="plc-stats">
        <Stat label="Cycle time" value={ms(status.cycleUs)} hint="Set under Variables › Outputs and cycle" />
        <Stat label="Scan time" value={ms(status.scanAvgUs)} hint="Average time one scan takes" />
        <Stat label="Longest scan" value={ms(status.scanMaxUs)} warn={status.scanMaxUs > status.cycleUs / 2} hint="Since start or reset of the statistics" />
        <Stat label="Latest start" value={ms(status.lateMaxUs)} warn={status.lateMaxUs > 1000} hint="How late a scan ever started. Target: below 1 ms" />
        <Stat label="Missed cycles" value={status.missed} warn={status.missed > 0} />
        <Stat label="Calculation errors" value={status.mathErrors} warn={status.mathErrors > 0} hint="Division by zero and similar; the result was set to 0" />
        <Stat label="Crashes" value={status.crashes} warn={status.crashes > 0} hint="Since the device was started" />
        <Stat label="Digital I/O" value={status.gpio ? "OK" : "not available"} warn={!status.gpio} />
      </div>
      {!status.realtime && <div className="alert alert-warning py-2 small">The runtime has no real-time rights: the cycle time is not guaranteed.</div>}
      <div className="d-flex align-items-center gap-2 mt-4 mb-2"><h6 className="mb-0">How late scans started</h6><span className="text-secondary small">ms, {total.toLocaleString()} cycles</span>
        <button type="button" className="btn btn-outline-secondary btn-sm ms-auto" disabled={busy} onClick={() => onCommand("clearstats")}>Reset statistics</button></div>
      <div className="plc-hist" role="img" aria-label="Histogram of start delays">
        {status.lateHist.map((n, i) => {
          const pc = (n / total) * 100;
          return (
            <div key={i} className="plc-histrow"><span>{LABEL[i]}</span><div><i className={i >= 5 ? "is-bad" : ""} style={{ width: `${n ? Math.max(0.4, pc) : 0}%` }} /></div>
              <b>{n ? (pc >= 0.01 ? `${pc.toFixed(2)} %` : `${n}×`) : "—"}</b></div>
          );
        })}
      </div>
      <h6 className="mt-4">Stored versions</h6>
      <table className="table table-sm align-middle">
        <tbody>
          {(versions || []).map((v) => (
            <tr key={v.version}>
              <td>Version {v.version} {v.current && <span className="badge text-bg-success ms-1">on the device</span>}</td>
              <td className="small text-secondary">{when(v.time)}</td><td>{v.comment}</td>
              <td className="text-end text-nowrap">
                {v.current ? <button type="button" className="btn btn-outline-secondary btn-sm" onClick={onOpen} title="Replace the project in the editor with this one">Open in editor</button>
                  : <button type="button" className="btn btn-outline-primary btn-sm" disabled={busy} onClick={() => onRollback(v)}>Go back to this</button>}
              </td>
            </tr>
          ))}
          {versions && versions.length === 0 && <tr><td className="text-secondary small">No program has been applied yet.</td></tr>}
        </tbody>
      </table>
    </div>
  );
}
