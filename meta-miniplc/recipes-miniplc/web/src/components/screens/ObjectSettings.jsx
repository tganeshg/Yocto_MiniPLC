import { useEffect, useId, useRef, useState } from "react";
import { CANVAS_H, CANVAS_W, FIELDS, LOOK, MIN_SIZE, TEXT_SIZES, TREND_COLORS, TYPE_OF, clampBox, shownValue, writes } from "../../domain/screens.js";

/*
 * ObjectSettings --- the selected object's settings (right of the canvas).
 * Props: o, problems ([{ field, text }]), tags (list), tagsById, pictures ([{ name, width, height }]),
 * onChange(patch), onDelete(), onFront(), onBack(), onUpload(file) -> picture name.
 */

/* A number field that keeps what is typed until it is a number; empty -> null. */
function NumField({ value, onChange, min, max, step = "any", placeholder, invalid }) {
  const [text, setText] = useState(value == null ? "" : String(value));
  const focused = useRef(false);
  useEffect(() => { if (!focused.current) setText(value == null ? "" : String(value)); }, [value]);
  return (
    <input type="number" className={`form-control form-control-sm ${invalid ? "is-invalid" : ""}`} value={text} min={min} max={max} step={step} placeholder={placeholder}
      onFocus={() => { focused.current = true; }}
      onBlur={() => { focused.current = false; setText(value == null ? "" : String(value)); }}
      onChange={(e) => {
        setText(e.target.value);
        if (e.target.value.trim() === "") onChange(null);
        else if (Number.isFinite(Number(e.target.value))) onChange(Number(e.target.value));
      }} />
  );
}

function Row({ label, children, hint, problem }) {
  return (
    <div className="mb-2">
      <label className="form-label small text-secondary mb-1">{label}</label>
      {children}
      {problem && <div className="small text-danger mt-1">{problem}</div>}
      {!problem && hint && <div className="small text-secondary mt-1">{hint}</div>}
    </div>
  );
}

function ColorField({ value, fallback, onChange, optional }) {
  return (
    <div className="d-flex align-items-center gap-2">
      <input type="color" className="form-control form-control-color form-control-sm" value={value || fallback} onChange={(e) => onChange(e.target.value)} />
      {optional && (value
        ? <button type="button" className="btn btn-link btn-sm p-0" onClick={() => onChange(null)}>Use the default</button>
        : <span className="small text-secondary">default</span>)}
    </div>
  );
}

/* Which tags a type takes: writes -> PLC program variables; trend, bar, gauge -> numbers. */
function tagChoices(o, tags) {
  const list = tags || [];
  if (writes(o)) return list.filter((t) => t.id.startsWith("plc.") && t.address >= 48000 && t.type !== "string" && (o.type !== "input" || t.type !== "bool"));
  if (o.type === "text_value") return list;
  return list.filter((t) => t.type !== "string");
}

function TagField({ o, value, onChange, tags, tagsById, problem }) {
  const id = useId();
  const t = tagsById[value];
  return (
    <>
      <input className={`form-control form-control-sm font-monospace ${problem ? "is-invalid" : ""}`} list={id} value={value || ""} placeholder={writes(o) ? "plc.…" : "tag"}
        spellCheck={false} onChange={(e) => onChange(e.target.value.trim())} />
      <datalist id={id}>{tagChoices(o, tags).map((x) => <option key={x.id} value={x.id}>{x.label && x.label !== x.id ? x.label : ""}</option>)}</datalist>
      {value && !problem && (
        <div className="small text-secondary mt-1">
          {t ? <>{t.type}{t.unit ? ` · ${t.unit}` : ""} · now {shownValue({}, t)} ({t.quality})</> : "Not on the device now: the display shows \"no tag\"."}
        </div>
      )}
    </>
  );
}

export default function ObjectSettings({ o, problems, tags, tagsById, pictures, onChange, onDelete, onFront, onBack, onUpload }) {
  /* false, not 0, for the fields a type does not have: React draws a 0 */
  const f = Object.fromEntries(Object.entries(FIELDS[o.type]).map(([k, v]) => [k, v || false]));
  const p = (field) => problems.filter((x) => x.field === field).map((x) => x.text).join("; ");
  const set = (k) => (v) => onChange({ [k]: v });
  const box = (k) => (v) => {
    if (v == null) return;
    const b = { x: o.x, y: o.y, w: o.w, h: o.h, [k]: v };
    if (k === "w") b.w = Math.min(b.w, CANVAS_W - b.x);
    if (k === "h") b.h = Math.min(b.h, CANVAS_H - b.y);
    onChange(clampBox(b));
  };
  const [upErr, setUpErr] = useState("");
  const [upBusy, setUpBusy] = useState(false);
  const pic = pictures.find((x) => x.name === o.picture);

  return (
    <div>
      <div className="d-flex align-items-center mb-2">
        <i className={`bi ${TYPE_OF[o.type].icon} me-2`} />
        <span className="fw-semibold flex-grow-1">{TYPE_OF[o.type].name}</span>
        <button type="button" className="btn btn-outline-secondary btn-sm me-1" title="Bring to front (drawn last)" onClick={onFront}><i className="bi bi-front" /></button>
        <button type="button" className="btn btn-outline-secondary btn-sm me-1" title="Send to back (drawn first)" onClick={onBack}><i className="bi bi-back" /></button>
        <button type="button" className="btn btn-outline-danger btn-sm" title="Delete (Del key)" onClick={onDelete}><i className="bi bi-trash" /></button>
      </div>

      <div className="row g-2 mb-2">
        {["x", "y", "w", "h"].map((k) => (
          <div className="col-3" key={k}>
            <label className="form-label small text-secondary mb-1">{k}</label>
            <NumField value={o[k]} onChange={box(k)} min={k === "w" || k === "h" ? MIN_SIZE : 0} step={1} />
          </div>
        ))}
      </div>

      {f.text && <Row label="Text" problem={p("text")}><textarea className="form-control form-control-sm" rows={2} value={o.text || ""} onChange={(e) => set("text")(e.target.value)} /></Row>}

      {f.tag && (
        <Row label={writes(o) ? "PLC variable" : "Tag"} problem={p("tag")}>
          <TagField o={o} value={o.tag} onChange={set("tag")} tags={tags} tagsById={tagsById} problem={p("tag")} />
        </Row>
      )}
      {f.tags && (
        <Row label="Tags (up to 4 lines)" problem={p("tags")}>
          {(o.tags || []).map((id, i) => (
            <div className="d-flex align-items-start gap-1 mb-1" key={i}>
              <span className="mt-1" style={{ width: 10, height: 10, borderRadius: "50%", background: TREND_COLORS[i], flex: "none" }} />
              <div className="flex-grow-1">
                <TagField o={o} value={id} tags={tags} tagsById={tagsById} onChange={(v) => set("tags")(o.tags.map((x, k) => (k === i ? v : x)))} />
              </div>
              {o.tags.length > 1 && <button type="button" className="btn btn-link btn-sm text-danger p-0 ms-1" title="Remove" onClick={() => set("tags")(o.tags.filter((_, k) => k !== i))}><i className="bi bi-x-lg" /></button>}
            </div>
          ))}
          {(o.tags || []).length < 4 && <button type="button" className="btn btn-link btn-sm p-0" onClick={() => set("tags")([...(o.tags || []), ""])}>Add a line</button>}
        </Row>
      )}

      {f.label && <Row label={f.label === 2 ? "Label" : "Label (may be empty)"} problem={p("label")}><input className="form-control form-control-sm" value={o.label || ""} onChange={(e) => set("label")(e.target.value)} /></Row>}

      {f.action && (
        <>
          <Row label="When tapped" problem={p("action")}>
            <select className="form-select form-select-sm" value={o.action} onChange={(e) => onChange(e.target.value === "set" ? { action: "set", value: o.value ?? 1 } : { action: "toggle" })}>
              <option value="set">Set a value</option>
              <option value="toggle">Toggle (BOOL: ON ↔ OFF)</option>
            </select>
          </Row>
          {o.action === "set" && <Row label="Value to set" problem={p("value")}><NumField value={o.value} onChange={set("value")} invalid={!!p("value")} /></Row>}
        </>
      )}

      {f.range && (
        <div className="row g-2 mb-2">
          <div className="col-6"><label className="form-label small text-secondary mb-1">Min</label><NumField value={o.min} onChange={set("min")} invalid={!!p("min")} /></div>
          <div className="col-6"><label className="form-label small text-secondary mb-1">Max</label><NumField value={o.max} onChange={set("max")} invalid={!!p("max")} /></div>
          {(p("min") || p("max")) && <div className="col-12 small text-danger">{[p("min"), p("max")].filter(Boolean).join("; ")}</div>}
          {o.type === "input" && <div className="col-12 small text-secondary">The display refuses a number outside min and max.</div>}
        </div>
      )}

      {(f.unit || f.decimals) && (
        <div className="row g-2 mb-2">
          {f.unit && (
            <div className="col-6">
              <label className="form-label small text-secondary mb-1">Unit</label>
              <input className="form-control form-control-sm" value={o.unit || ""} placeholder={tagsById[o.tag]?.unit || "the tag's"} onChange={(e) => set("unit")(e.target.value)} />
            </div>
          )}
          {f.decimals && (
            <div className="col-6">
              <label className="form-label small text-secondary mb-1">Decimals</label>
              <select className="form-select form-select-sm" value={o.decimals ?? ""} onChange={(e) => set("decimals")(e.target.value === "" ? null : Number(e.target.value))}>
                <option value="">auto</option>
                {[0, 1, 2, 3, 4, 5, 6].map((n) => <option key={n} value={n}>{n}</option>)}
              </select>
            </div>
          )}
          {(p("unit") || p("decimals")) && <div className="col-12 small text-danger">{[p("unit"), p("decimals")].filter(Boolean).join("; ")}</div>}
        </div>
      )}

      {f.size && (
        <Row label="Text size">
          <select className="form-select form-select-sm" value={o.size || 16} onChange={(e) => set("size")(Number(e.target.value))}>
            {TEXT_SIZES.map((s) => <option key={s} value={s}>{s} px</option>)}
          </select>
        </Row>
      )}
      {f.color && <Row label={o.type === "button" || o.type === "bar" ? "Color" : "Text color"}><ColorField value={o.color} fallback={o.type === "button" || o.type === "bar" ? LOOK.accent : LOOK.text} onChange={set("color")} optional /></Row>}

      {f.lamp && (
        <>
          <div className="row g-2 mb-2">
            <div className="col-6"><label className="form-label small text-secondary mb-1">On</label><ColorField value={o.onColor} fallback={LOOK.green} onChange={set("onColor")} /></div>
            <div className="col-6"><label className="form-label small text-secondary mb-1">Off</label><ColorField value={o.offColor} fallback={LOOK.off} onChange={set("offColor")} /></div>
          </div>
          <Row label="On from (for a number tag)" hint="Empty: on when the value is not 0." problem={p("limit")}>
            <NumField value={o.limit} onChange={set("limit")} placeholder="not 0" />
          </Row>
        </>
      )}

      {f.bands && (
        <Row label="Color bands (up to 4)" problem={p("bands")}>
          {(o.bands || []).map((b, i) => (
            <div className="d-flex align-items-center gap-1 mb-1" key={i}>
              <NumField value={b.from} onChange={(v) => set("bands")(o.bands.map((x, k) => (k === i ? { ...x, from: v } : x)))} />
              <span className="small text-secondary">to</span>
              <NumField value={b.to} onChange={(v) => set("bands")(o.bands.map((x, k) => (k === i ? { ...x, to: v } : x)))} />
              <input type="color" className="form-control form-control-color form-control-sm flex-none" value={b.color} onChange={(e) => set("bands")(o.bands.map((x, k) => (k === i ? { ...x, color: e.target.value } : x)))} />
              <button type="button" className="btn btn-link btn-sm text-danger p-0" title="Remove" onClick={() => set("bands")(o.bands.filter((_, k) => k !== i))}><i className="bi bi-x-lg" /></button>
            </div>
          ))}
          {(o.bands || []).length < 4 && (
            <button type="button" className="btn btn-link btn-sm p-0" onClick={() => set("bands")([...(o.bands || []), { from: o.min ?? 0, to: o.max ?? 100, color: [LOOK.green, LOOK.yellow, LOOK.red, LOOK.accent][(o.bands || []).length] }])}>Add a band</button>
          )}
        </Row>
      )}

      {f.minutes && (
        <Row label="Time shown">
          <select className="form-select form-select-sm" value={o.minutes || 1} onChange={(e) => set("minutes")(Number(e.target.value))}>
            {[1, 2, 3, 4, 5, 6, 7, 8, 9, 10].map((m) => <option key={m} value={m}>last {m} min</option>)}
          </select>
          <div className="small text-secondary mt-1">The display keeps 10 minutes in memory, a value a second; after a restart the line starts again.</div>
        </Row>
      )}

      {f.picture && (
        <Row label="Picture" problem={p("picture") || upErr}>
          <select className="form-select form-select-sm mb-1" value={o.picture || ""} onChange={(e) => set("picture")(e.target.value)}>
            <option value="">(choose)</option>
            {pictures.map((x) => <option key={x.name} value={x.name}>{x.name} ({x.width} x {x.height})</option>)}
            {o.picture && !pic && <option value={o.picture}>{o.picture} (not on the device)</option>}
          </select>
          <label className={`btn btn-outline-secondary btn-sm ${upBusy ? "disabled" : ""}`}>
            {upBusy ? <span className="spinner-border spinner-border-sm me-1" /> : <i className="bi bi-upload me-1" />}PNG or JPG…
            <input type="file" accept="image/png,image/jpeg" hidden disabled={upBusy} onChange={async (e) => {
              const file = e.target.files?.[0];
              e.target.value = "";
              if (!file) return;
              setUpErr("");
              setUpBusy(true);
              try { set("picture")(await onUpload(file)); } catch (err) { setUpErr(err.message); } finally { setUpBusy(false); }
            }} />
          </label>
          <div className="small text-secondary mt-1">
            Made at the object's size ({o.w} x {o.h}), aspect kept, and stored on the device at once.
            {pic && (pic.width !== o.w || pic.height !== o.h) && <> The picture is {pic.width} x {pic.height}; the display shows it centered, cut at the object's edges.</>}
          </div>
        </Row>
      )}

      {writes(o) && (
        <div className="small text-secondary border-top pt-2 mt-2">
          The display asks Yes or No before every change, and only while the PLC runs. A variable the program writes in every scan cannot be changed from the display: the program writes it again at once.
        </div>
      )}
    </div>
  );
}
