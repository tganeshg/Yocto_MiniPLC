import { LOOK, TREND_COLORS, chip, numText, shownValue, unitOf, valueOf } from "../../domain/screens.js";

/*
 * ScreenObject --- one object of a Screens page, drawn as the display draws it
 * (miniplc-hmi screens_view.c): the same sizes, colors, quality chips and dimming.
 * Used by the editor's canvas and by its preview. Pixels are display pixels.
 *
 * Props: o (the object), tags (by id), pic (picture URL or null), hist (trend samples
 * by tag id, one a second), plcRunning (buttons and inputs are grey otherwise).
 */

const px = (n) => ({ fontSize: `${n}px`, lineHeight: 1.2 });
const alpha = (hex, a) => `${hex}${Math.round(a * 255).toString(16).padStart(2, "0")}`;

function Chip({ c }) {
  if (!c?.text) return null;
  return <span className="scr-chip" style={{ color: c.color === LOOK.off ? LOOK.muted : c.color, background: alpha(c.color, 0.2) }}>{c.text}</span>;
}

/* number, text value, number input: label above, value, unit and chip in a row */
function ValueRow({ o, t, plcRunning }) {
  const good = t?.quality === "good";
  const size = o.size || 16;
  const val = shownValue(o, t);
  const unit = o.type !== "text_value" && t?.type !== "bool" ? unitOf(o, t) : "";
  return (
    <div className="scr-col">
      {o.label && <div className="scr-ell" style={{ ...px(14), color: LOOK.muted }}>{o.label}</div>}
      <div className="scr-row">
        {o.type === "input" ? (
          <span className="scr-inbox" style={{ ...px(size), color: good ? LOOK.text : LOOK.muted, opacity: plcRunning && t ? 1 : 0.4 }}>{val}</span>
        ) : (
          <span className={o.type === "text_value" ? "scr-ell" : ""}
            style={{ ...px(size), color: good ? o.color || LOOK.text : LOOK.muted, maxWidth: o.type === "text_value" ? Math.max(40, o.w - 80) : undefined }}>{val}</span>
        )}
        {unit && <span style={{ ...px(16), color: LOOK.muted }}>{unit}</span>}
        <Chip c={chip(t)} />
      </div>
    </div>
  );
}

function Lamp({ o, t }) {
  const good = t?.quality === "good";
  const v = valueOf(t);
  const on = v != null && (o.limit != null && o.limit !== "" ? v >= o.limit : v !== 0);
  const size = o.size || 16, d = Math.min(size + 2, o.h);
  return (
    <div className="scr-row h-100" style={{ gap: 8 }}>
      <span style={{ width: d, height: d, borderRadius: "50%", flex: "none", background: on ? o.onColor || LOOK.green : o.offColor || LOOK.off, opacity: good ? 1 : 0.4 }} />
      {o.label && <span className="scr-ell" style={{ ...px(size), color: good ? LOOK.text : LOOK.muted, flex: 1 }}>{o.label}</span>}
      {!good && <Chip c={chip(t)} />}
    </div>
  );
}

function Bar({ o, t }) {
  const good = t?.quality === "good";
  const v = valueOf(t);
  const f = v != null && o.max > o.min ? Math.max(0, Math.min(1, (v - o.min) / (o.max - o.min))) : 0;
  const u = unitOf(o, t);
  return (
    <>
      <div className="scr-row" style={{ gap: 6 }}>
        <span className="scr-ell" style={{ ...px(14), color: LOOK.muted, flex: 1 }}>{o.label}</span>
        <span style={{ ...px(14), color: good ? o.color || LOOK.text : LOOK.muted }}>{v == null ? "--" : `${numText(v, o.decimals)}${u ? ` ${u}` : ""}`}</span>
        {!good && <Chip c={chip(t)} />}
      </div>
      <div style={{ position: "absolute", left: 0, bottom: 0, width: o.w, height: Math.max(8, o.h - 22), borderRadius: 4, background: alpha(LOOK.off, 0.5) }}>
        <div style={{ width: `${f * 100}%`, height: "100%", borderRadius: 4, background: o.color || LOOK.accent, opacity: good ? 1 : 0.4 }} />
      </div>
    </>
  );
}

function Gauge({ o, t }) {
  const good = t?.quality === "good";
  const d = Math.min(o.w, o.h), c = d / 2, r = c - 3;
  const ok = o.max > o.min;
  const frac = (x) => (ok ? Math.max(0, Math.min(1, (x - o.min) / (o.max - o.min))) : 0);
  const pt = (f, rr) => { const a = ((135 + 270 * f) * Math.PI) / 180; return [c + rr * Math.cos(a), c + rr * Math.sin(a)]; };
  const arc = (f0, f1) => {
    const [x0, y0] = pt(f0, r), [x1, y1] = pt(f1, r);
    return `M${x0} ${y0} A${r} ${r} 0 ${(f1 - f0) * 270 > 180 ? 1 : 0} 1 ${x1} ${y1}`;
  };
  const bandOf = (f) => (o.bands || []).find((b) => f >= frac(b.from) - 1e-9 && f <= frac(b.to) + 1e-9);
  const v = valueOf(t);
  const u = unitOf(o, t);
  return (
    <>
      <svg width={d} height={d} style={{ position: "absolute", left: (o.w - d) / 2, top: 0, overflow: "visible" }}>
        <path d={arc(0, 1)} stroke={LOOK.border} strokeWidth={4} fill="none" />
        {(o.bands || []).map((b, i) => <path key={i} d={arc(frac(b.from), frac(b.to))} stroke={b.color} strokeWidth={6} fill="none" />)}
        {Array.from({ length: 26 }, (_, i) => {
          const f = i / 25, major = i % 5 === 0, [x0, y0] = pt(f, r - 3), [x1, y1] = pt(f, r - 3 - (major ? 10 : 6));
          return <line key={i} x1={x0} y1={y0} x2={x1} y2={y1} stroke={bandOf(f)?.color || LOOK.muted} strokeWidth={major ? 2 : 1} />;
        })}
        {d >= 120 && Array.from({ length: 6 }, (_, i) => {
          const [x, y] = pt(i / 5, r - 28);
          return <text key={i} x={x} y={y} fill={LOOK.muted} fontSize={14} textAnchor="middle" dominantBaseline="middle">{numText(o.min + ((o.max - o.min) * i) / 5, o.decimals)}</text>;
        })}
        {v != null && (() => { const [x, y] = pt(frac(v), c - 14); return <line x1={c} y1={c} x2={x} y2={y} stroke={good ? LOOK.text : LOOK.muted} strokeWidth={4} strokeLinecap="round" />; })()}
      </svg>
      <div className="scr-col" style={{ position: "absolute", top: (d * 55) / 100, left: (o.w - d) / 2 + d / 5, width: d - 2 * (d / 5), alignItems: "center", textAlign: "center" }}>
        <span style={{ ...px(d >= 160 ? 24 : 16), color: good ? LOOK.text : LOOK.muted }}>{v == null ? "--" : `${numText(v, o.decimals)}${u ? ` ${u}` : ""}`}</span>
        {o.label && <span style={{ ...px(14), color: LOOK.muted }}>{o.label}</span>}
        <Chip c={chip(t)} />
      </div>
    </>
  );
}

function Trend({ o, tags, hist }) {
  const pts = (o.minutes || 1) * 60;
  const ok = o.max > o.min;
  const missing = (o.tags || []).some((id) => tags[id]?.quality !== "good");
  const series = (o.tags || []).map((id) => {
    const h = (hist?.[id] || []).slice(-pts), off = pts - h.length, segs = [];
    let cur = "";
    h.forEach((x, i) => {
      if (x == null || !Number.isFinite(x) || !ok) { if (cur) segs.push(cur); cur = ""; return; }
      const f = Math.max(0, Math.min(1, (x - o.min) / (o.max - o.min)));
      cur += `${off + i},${(1 - f) * 1000} `;
    });
    if (cur) segs.push(cur);
    return segs;
  });
  return (
    <div className="scr-col h-100" style={{ gap: 2 }}>
      <div className="d-flex flex-wrap align-items-center" style={{ columnGap: 10 }}>
        {o.label && <span style={{ ...px(14), color: LOOK.muted }}>{o.label}</span>}
        {(o.tags || []).map((id, i) => <span key={i} style={{ ...px(14), color: TREND_COLORS[i] }}>{id || "(no tag)"}</span>)}
        {missing && <Chip c={{ text: "no value", color: LOOK.yellow }} />}
      </div>
      <div className="d-flex flex-grow-1" style={{ minHeight: 20, gap: 6 }}>
        <div className="d-flex flex-column justify-content-between" style={{ ...px(14), color: LOOK.muted }}>
          <span>{numText(o.max, o.decimals)}</span><span>{numText(o.min, o.decimals)}</span>
        </div>
        <svg className="flex-grow-1" viewBox={`0 0 ${pts - 1} 1000`} preserveAspectRatio="none" style={{ border: `1px solid ${LOOK.border}`, padding: 2 }}>
          <line x1={0} y1={500} x2={pts - 1} y2={500} stroke={LOOK.border} vectorEffect="non-scaling-stroke" />
          {series.map((segs, i) => segs.map((s, k) => (
            <polyline key={`${i}-${k}`} points={s} fill="none" stroke={TREND_COLORS[i]} strokeWidth={2} vectorEffect="non-scaling-stroke" />
          )))}
        </svg>
      </div>
    </div>
  );
}

function Button({ o, t, plcRunning }) {
  const good = t?.quality === "good";
  const on = good && valueOf(t);
  const usable = plcRunning && t && (o.action !== "toggle" || (good && t.type !== "string"));
  return (
    <>
      <div className="scr-btn" style={{ background: o.color || LOOK.accent, opacity: usable ? 1 : 0.4, ...px(o.h >= 48 ? 24 : 16) }}>
        <span className="scr-ell" style={{ maxWidth: o.w - 12 }}>{o.label}</span>
        {o.action === "toggle" && <span className="scr-btn-dot" style={{ background: on ? LOOK.green : LOOK.off }} />}
      </div>
      {!t && <div style={{ position: "absolute", bottom: 0, left: 0, right: 0, textAlign: "center" }}><Chip c={chip(t)} /></div>}
    </>
  );
}

export default function ScreenObject({ o, tags, pic, hist, plcRunning }) {
  const t = o.tag ? tags[o.tag] : undefined;
  switch (o.type) {
    case "text":
      return <div style={{ ...px(o.size || 16), color: o.color || LOOK.text, width: o.w, whiteSpace: "pre-wrap", overflowWrap: "anywhere" }}>{o.text}</div>;
    case "number":
    case "text_value":
    case "input":
      return <ValueRow o={o} t={t} plcRunning={plcRunning} />;
    case "lamp":
      return <Lamp o={o} t={t} />;
    case "bar":
      return <Bar o={o} t={t} />;
    case "gauge":
      return <Gauge o={o} t={t} />;
    case "trend":
      return <Trend o={o} tags={tags} hist={hist} />;
    case "picture":
      return pic ? <div className="scr-pic"><img src={pic} alt={o.picture} draggable={false} /></div>
        : <div className="scr-pic" style={{ border: `1px solid ${LOOK.border}`, ...px(14), color: LOOK.muted }}>no picture</div>;
    case "button":
      return <Button o={o} t={t} plcRunning={plcRunning} />;
    default:
      return null;
  }
}
