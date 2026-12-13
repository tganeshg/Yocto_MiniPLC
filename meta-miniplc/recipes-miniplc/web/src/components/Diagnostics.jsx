import { usePoll } from "../hooks/usePoll.js";
import { getDiagnostics } from "../api/system.js";
import { buildNote, fmtBuildTime, runText } from "../domain/about.js";

/*
 * Diagnostics (Status page) --- for service, not customers: the build, the kernel, the
 * board, and each part of the software with its build and whether it runs.
 * LIVE: GET /api/system/diagnostics, every 10 s.
 */
function Item({ label, children }) {
  return (
    <div className="col-6 col-lg-3">
      <div className="mdcu-stat-label">{label}</div>
      <div className="small text-break">{children || "–"}</div>
    </div>
  );
}

export default function Diagnostics() {
  const { data: d, error } = usePoll(getDiagnostics, 10000);
  if (!d) {
    return error
      ? <div className="alert alert-warning mt-3">The device does not answer: {error.message}</div>
      : <div className="mdcu-card mt-3 text-secondary small">Loading…</div>;
  }
  return (
    <div className="mdcu-card mt-3">
      <div className="row g-3 mb-3">
        <Item label="Version">{d.version}</Item>
        <Item label="Build">{fmtBuildTime(d.buildTime)}</Item>
        <Item label="Commit"><span className="font-monospace">{d.commit}</span></Item>
        <Item label="Kernel">{d.kernel}{d.realtime ? " · real-time" : ""}</Item>
        <Item label="Board">{d.board}</Item>
        <Item label="Board serial"><span className="font-monospace">{d.boardSerial}</span></Item>
        <Item label="Host name"><span className="font-monospace">{d.hostname}</span></Item>
        <Item label="OS">{d.os}</Item>
      </div>
      <div className="d-flex align-items-center gap-2 mb-2">
        <i className="bi bi-boxes" />
        <div className="mdcu-stat-label mb-0">Parts</div>
        <span className={`badge ms-auto ${d.release && !d.partsDiffer ? "text-bg-success" : "text-bg-warning"}`}>{buildNote(d)}</span>
      </div>
      <div className="table-responsive">
        <table className="table table-sm align-middle mb-0">
          <thead><tr><th>Part</th><th>Version</th><th>Build</th><th>Running</th></tr></thead>
          <tbody>
            {d.parts.map((p) => {
              const r = runText(p);
              return (
                <tr key={p.id} className={p.differs ? "table-warning" : ""}>
                  <td>{p.name}<div className="small text-secondary font-monospace">{p.id}</div></td>
                  <td>{p.version || "–"}</td>
                  <td className="font-monospace">{p.build || "–"}{p.differs && <i className="bi bi-exclamation-triangle ms-1 text-warning" title="not the build listed for this release" />}</td>
                  <td className={r.cls}>{r.text}</td>
                </tr>
              );
            })}
          </tbody>
        </table>
      </div>
      <div className="small text-secondary mt-2">
        A part shows a warning when it is not the build this release was made with, for example
        after it was copied on by hand.
      </div>
    </div>
  );
}
