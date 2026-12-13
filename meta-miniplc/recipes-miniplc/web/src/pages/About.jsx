import { Link } from "react-router-dom";
import { usePoll } from "../hooks/usePoll.js";
import { getAbout } from "../api/system.js";
import { fmtDate, modelLine } from "../domain/about.js";
import logo from "../assets/flexidon-logo.png";

/*
 * About --- the product as the customer sees it: the same six tiles as the display's
 * About tab, and the way to the open-source licenses. Technical detail (builds, parts,
 * kernel) is on Status > Diagnostics. LIVE: GET /api/system/about.
 */
function Tile({ label, value, sub, children }) {
  return (
    <div className="col-12 col-sm-6 col-xl-4">
      <div className="mdcu-card h-100">
        <div className="mdcu-stat-label">{label}</div>
        <div className="fs-5 fw-semibold mt-1 text-truncate" title={typeof value === "string" ? value : undefined}>{value || "–"}</div>
        <div className="small text-secondary text-truncate">{children || sub}</div>
      </div>
    </div>
  );
}

export default function About() {
  const { data: a, error } = usePoll(getAbout, 30000);
  if (!a) {
    return error
      ? <div className="alert alert-warning">The device does not answer: {error.message}</div>
      : <div className="text-secondary small">Loading…</div>;
  }
  const web = a.supportWeb && (/^https?:/.test(a.supportWeb) ? a.supportWeb : `https://${a.supportWeb}`);
  return (
    <>
      <div className="mdcu-card d-flex align-items-center gap-3 mb-3">
        <img src={logo} alt="" width="48" height="48" />
        <div className="min-w-0">
          <div className="fs-4 fw-semibold">{a.product}</div>
          <div className="text-secondary small">{[a.tagline, a.version && `Version ${a.version}`].filter(Boolean).join(" · ")}</div>
        </div>
      </div>
      <div className="row g-3">
        <Tile label="Version" value={a.version} sub={a.releaseDate ? `Released ${fmtDate(a.releaseDate)}` : ""} />
        <Tile label="Serial number" value={a.serial} sub={modelLine(a)} />
        <Tile label="Network" value={a.ip || "not connected"} sub={a.mac && `MAC ${a.mac}`} />
        <Tile label="Support" value={a.supportEmail}>
          {web ? <a href={web} target="_blank" rel="noreferrer">{a.supportWeb}</a> : ""}
        </Tile>
        <Tile label="Manufacturer" value={a.manufacturer}
          sub={a.copyrightYear ? `© ${a.copyrightYear} · all rights reserved` : ""} />
        <Tile label="Open-source licenses" value={<Link to="/about/licenses">View licenses <i className="bi bi-arrow-right" /></Link>}
          sub="This product contains open-source software" />
      </div>
    </>
  );
}
