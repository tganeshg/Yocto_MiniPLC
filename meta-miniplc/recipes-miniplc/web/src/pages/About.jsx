import { usePoll } from "../hooks/usePoll.js";
import { getAbout } from "../api/system.js";
import { buildNote, fmtBuildTime, runText } from "../domain/about.js";

/*
 * About --- the same six tiles as the display's About tab (version, build, kernel,
 * hardware, license, credits), then the parts with their build and whether they run,
 * and the open-source software with its license. LIVE: GET /api/system/about, every
 * 10 s (the running column).
 */
function Tile({ label, value, sub, led }) {
  return (
    <div className="col-12 col-sm-6 col-xl-4">
      <div className="mdcu-card h-100">
        <div className="mdcu-stat-label d-flex align-items-center gap-2">
          {led && <span className={`d-inline-block rounded-circle bg-${led}`} style={{ width: 8, height: 8 }} />}
          {label}
        </div>
        <div className="fs-5 fw-semibold mt-1 text-truncate" title={value}>{value || "unknown"}</div>
        <div className="small text-secondary text-truncate" title={sub}>{sub}</div>
      </div>
    </div>
  );
}

export default function About() {
  const { data: a, error } = usePoll(getAbout, 10000);
  if (!a) {
    return error
      ? <div className="alert alert-warning">The device does not answer: {error.message}</div>
      : <div className="text-secondary small">Loading…</div>;
  }
  const cr = a.credits || [];
  return (
    <>
      <div className="row g-3">
        <Tile label="Version" value={`${a.product} ${a.version || ""}`.trim()} led={a.release && !a.partsDiffer ? "success" : "warning"}
          sub={[fmtBuildTime(a.buildTime).slice(0, 10), a.commit].filter(Boolean).join(" · ")} />
        <Tile label="Build" value={fmtBuildTime(a.buildTime) || "unknown"} sub={buildNote(a)} />
        <Tile label="Kernel" value={a.kernel} sub={a.realtime ? "Real-time · Yocto kirkstone" : "Yocto kirkstone"} />
        <Tile label="Hardware" value={a.model} sub={[a.serial && `Serial ${a.serial}`, a.mac].filter(Boolean).join(" · ")} />
        <Tile label="License" value={a.license} sub={a.licenseNote} />
        <Tile label="Credits" value={`${cr.length} open-source parts`} sub={cr.slice(0, 4).map((c) => c.name).join(", ") + (cr.length > 4 ? ", …" : "")} />
      </div>

      <div className="row g-3 mt-0">
        <div className="col-12 col-xl-7">
          <div className="mdcu-card h-100">
            <div className="d-flex align-items-center gap-2 mb-2">
              <i className="bi bi-boxes" />
              <div className="mdcu-stat-label mb-0">Parts</div>
              {a.partsDiffer > 0 && <span className="badge text-bg-warning ms-auto">{buildNote(a)}</span>}
            </div>
            <table className="table table-sm align-middle mb-0">
              <thead><tr><th>Part</th><th>Version</th><th>Build</th><th>Running</th></tr></thead>
              <tbody>
                {a.parts.map((p) => {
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
            <div className="small text-secondary mt-2">
              {a.hostname && <>Host name <span className="font-monospace">{a.hostname}</span>. </>}
              {a.os && <>{a.os}. </>}
              A part shows a warning when it is not the build this release was made with, for
              example after it was copied on by hand.
            </div>
          </div>
        </div>
        <div className="col-12 col-xl-5">
          <div className="mdcu-card h-100">
            <div className="d-flex align-items-center gap-2 mb-2">
              <i className="bi bi-heart" />
              <div className="mdcu-stat-label mb-0">Open-source parts</div>
            </div>
            <table className="table table-sm mb-0">
              <thead><tr><th>Name</th><th>License</th><th>Used by</th></tr></thead>
              <tbody>
                {cr.map((c) => (
                  <tr key={c.name}>
                    <td>{c.name}{c.version && <span className="text-secondary"> {c.version}</span>}</td>
                    <td className="small">{c.license}</td>
                    <td className="small text-secondary">{c.usedBy}</td>
                  </tr>
                ))}
              </tbody>
            </table>
            <div className="small text-secondary mt-2">{a.license} for FlexiDon iX itself; {a.licenseNote}.</div>
          </div>
        </div>
      </div>
    </>
  );
}
