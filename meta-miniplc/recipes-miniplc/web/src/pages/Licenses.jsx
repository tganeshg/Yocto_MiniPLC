import { Fragment, useEffect, useMemo, useState } from "react";
import { Link } from "react-router-dom";
import { getLicenses, getLicenseText } from "../api/system.js";
import { cleanVersion, fileLabel, filterComponents, licenseFiles } from "../domain/about.js";

/*
 * Licenses --- every open-source component in the device with its license, and the
 * license texts themselves (loaded when a row is opened). Linked from About.
 * LIVE: GET /api/system/licenses, read once.
 */
function Texts({ c }) {
  const files = licenseFiles(c);
  const [file, setFile] = useState(files[0]);
  const [text, setText] = useState({ file: null, body: "", error: null });
  useEffect(() => {
    if (!file) return undefined;
    let alive = true;
    getLicenseText(c.name, file).then(
      (body) => alive && setText({ file, body, error: null }),
      (e) => alive && setText({ file, body: "", error: e.message }));
    return () => { alive = false; };
  }, [c.name, file]);
  if (!files.length) return <div className="small text-secondary">No license text was shipped for this component.</div>;
  return (
    <>
      {files.length > 1 && (
        <div className="d-flex flex-wrap gap-1 mb-2">
          {files.map((f) => (
            <button key={f} type="button" className={`btn btn-sm ${f === file ? "btn-primary" : "btn-outline-secondary"}`}
              onClick={() => setFile(f)}>{fileLabel(f)}</button>
          ))}
        </div>
      )}
      {text.error ? <div className="small text-danger">{text.error}</div>
        : text.file !== file ? <div className="small text-secondary">Loading…</div>
        : <pre className="small border rounded p-2 mb-0" style={{ maxHeight: 360, overflow: "auto", whiteSpace: "pre-wrap" }}>{text.body}</pre>}
    </>
  );
}

export default function Licenses() {
  const [data, setData] = useState(null);
  const [error, setError] = useState(null);
  const [q, setQ] = useState("");
  const [open, setOpen] = useState(null);
  useEffect(() => {
    let alive = true;
    getLicenses().then((d) => alive && setData(d), (e) => alive && setError(e));
    return () => { alive = false; };
  }, []);
  const list = useMemo(() => filterComponents(data?.components || [], q), [data, q]);

  if (!data) {
    return error
      ? <div className="alert alert-warning">The device does not answer: {error.message}</div>
      : <div className="text-secondary small">Loading…</div>;
  }
  return (
    <div className="mdcu-card">
      <div className="mb-2"><Link to="/about"><i className="bi bi-arrow-left" /> About</Link></div>
      <p className="small mb-2">
        {data.product} contains the open-source software listed here, each under its own license.
        For software under the GPL or LGPL, the complete source code is available on request for
        three years from the date of purchase
        {data.sourceOfferEmail ? <>: <a href={`mailto:${data.sourceOfferEmail}`}>{data.sourceOfferEmail}</a></> : ""}.
      </p>
      <input type="search" className="form-control form-control-sm mb-2" placeholder={`Search ${data.components.length} components`}
        aria-label="Search components" value={q} onChange={(e) => setQ(e.target.value)} />
      {!data.components.length && <div className="small text-secondary">No license list on this device.</div>}
      <div className="table-responsive">
        <table className="table table-sm align-middle mb-0">
          <thead><tr><th>Component</th><th>Version</th><th>License</th></tr></thead>
          <tbody>
            {list.map((c) => (
              <Fragment key={c.name}>
                <tr role="button" tabIndex={0} aria-expanded={open === c.name}
                  onClick={() => setOpen(open === c.name ? null : c.name)}
                  onKeyDown={(e) => { if (e.key === "Enter" || e.key === " ") { e.preventDefault(); setOpen(open === c.name ? null : c.name); } }}>
                  <td>{c.name}</td>
                  <td className="small text-secondary text-break">{cleanVersion(c.version)}</td>
                  <td className="small text-primary">{c.license} <i className={`bi bi-chevron-${open === c.name ? "up" : "down"}`} /></td>
                </tr>
                {open === c.name && (
                  <tr><td colSpan={3}><Texts c={c} /></td></tr>
                )}
              </Fragment>
            ))}
          </tbody>
        </table>
      </div>
    </div>
  );
}
