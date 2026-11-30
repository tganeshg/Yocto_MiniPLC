import { useEffect, useRef, useState } from "react";
import { liveText } from "../../domain/plc/names.js";

/* Trend --- the last two minutes of chosen values, live or simulated. One strip each, so
 * that values of different size stay readable. */

const SPAN = 120000, W = 800, H = 54;

export default function Trend({ live, stamp, options, chosen, onChosen }) {
  const data = useRef(new Map());
  const [, tick] = useState(0);

  useEffect(() => {
    if (!live || !stamp) return;
    for (const n of chosen) {
      const x = live(n.toLowerCase());
      if (!x || x.v == null) continue;
      const s = data.current.get(n) || { type: x.type, pts: [] };
      s.type = x.type;
      if (s.pts.length && stamp < s.pts[s.pts.length - 1][0]) s.pts = [];
      s.pts.push([stamp, Number(x.v)]);
      while (s.pts.length && stamp - s.pts[0][0] > SPAN) s.pts.shift();
      data.current.set(n, s);
    }
    tick((k) => k + 1);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [stamp]);

  return (
    <div className="plc-pane">
      <div className="d-flex flex-wrap align-items-center gap-2 mb-3">
        <select className="form-select form-select-sm w-auto" aria-label="Add a value" value="" onChange={(ev) => ev.target.value && onChosen([...chosen, ev.target.value])}>
          <option value="">Add a value…</option>
          {options.filter((o) => !chosen.includes(o)).map((o) => <option key={o}>{o}</option>)}
        </select>
        {!live && <span className="text-secondary small">Go online or start a simulation to record values.</span>}
      </div>
      {chosen.length === 0 && <div className="text-secondary small">Choose values to see them over time (2 minutes).</div>}
      {chosen.map((n) => {
        const s = data.current.get(n), pts = s?.pts || [];
        const bool = s?.type === "BOOL";
        let lo = bool ? 0 : Math.min(...pts.map((p) => p[1])), hi = bool ? 1 : Math.max(...pts.map((p) => p[1]));
        if (!pts.length) { lo = 0; hi = 1; }
        if (hi - lo < 1e-9) { const d = Math.abs(hi) * 0.1 || 1; lo -= d; hi += d; }
        const end = pts.length ? pts[pts.length - 1][0] : 0;
        const X = (t) => W - ((end - t) / SPAN) * W, Y = (v) => H - 6 - ((v - lo) / (hi - lo)) * (H - 12);
        const line = pts.map((p, i) => (i && bool ? `H${X(p[0]).toFixed(1)} V${Y(p[1]).toFixed(1)}` : `${i ? "L" : "M"}${X(p[0]).toFixed(1)},${Y(p[1]).toFixed(1)}`)).join(" ");
        return (
          <div key={n} className="plc-strip">
            <div className="plc-striphead">
              <span className="font-monospace">{n}</span>
              <b>{pts.length ? liveText(pts[pts.length - 1][1], s.type) : "—"}</b>
              <span className="text-secondary small">{bool || !pts.length ? "" : `${liveText(lo, s.type)} … ${liveText(hi, s.type)}`}</span>
              <button type="button" className="btn btn-link btn-sm p-0 text-secondary ms-auto" aria-label={`Remove ${n}`} onClick={() => onChosen(chosen.filter((x) => x !== n))}><i className="bi bi-x-lg" /></button>
            </div>
            <svg viewBox={`0 0 ${W} ${H}`} preserveAspectRatio="none" className="plc-stripsvg" role="img" aria-label={`Trend of ${n}`}>
              {[1, 2, 3].map((k) => <line key={k} className="plc-stripgrid" x1={(W / 4) * k} x2={(W / 4) * k} y1="0" y2={H} />)}
              <path className="plc-stripline" d={line} vectorEffect="non-scaling-stroke" />
            </svg>
          </div>
        );
      })}
      {chosen.length > 0 && <div className="d-flex justify-content-between text-secondary small"><span>−2 min</span><span>−1 min</span><span>now</span></div>}
    </div>
  );
}
