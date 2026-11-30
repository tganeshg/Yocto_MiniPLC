import { useEffect, useMemo, useRef, useState } from "react";
import { GROUPS, boxDef, elementHint, isCoil, makeElement } from "../../domain/plc/catalog.js";
import {
  addBranch, addLevel, elements, findElement, freshIds, insertInto, insertPoint, moveNode, newRung, nodeAt, parentPar, removeAt, replaceAt,
} from "../../domain/plc/project.js";
import { liveText } from "../../domain/plc/names.js";

/*
 * LadderEditor --- rungs drawn as SVG from the logic tree. Elements are selected by
 * click, edited in the strip below the toolbar, and moved by dragging. With `probe`
 * (power after each element) and `live` (value of a name) the rungs show power flow.
 */

const CW = 96, RH = 62, WIRE_Y = 34, GAP = 22, PAD = 14, BOX_W = 168, LINE = 17, BOX_HEAD = 22;

/* ---- layout: every node gets x, y (its wire), w, h ---- */

function boxRows(e, blocks) {
  const d = boxDef(e.fn, blocks);
  return [...d.ins.map(([k]) => ["in", k]), ...d.outs.map(([k]) => ["out", k])];
}

function measure(n, blocks) {
  if (n.t === "ser") {
    const kids = n.items.map((x) => measure(x, blocks));
    const up = Math.max(WIRE_Y, ...kids.map((k) => k.up));
    const down = Math.max(RH - WIRE_Y, ...kids.map((k) => k.down));
    return { n, kids, up, down, w: kids.reduce((a, k) => a + k.w, 0) + GAP * (kids.length + 1) };
  }
  if (n.t === "par") {
    const kids = n.branches.map((x) => measure(x, blocks));
    const w = Math.max(60, ...kids.map((k) => k.w)) + 2 * PAD;
    return { n, kids, w, up: kids[0].up, down: kids[0].down + kids.slice(1).reduce((a, k) => a + k.up + k.down, 0) };
  }
  if (n.t === "box") {
    const rows = boxRows(n, blocks).length;
    return { n, w: BOX_W, up: WIRE_Y + (n.inst !== undefined ? 8 : 0), down: BOX_HEAD + rows * LINE + 6 - 12 };
  }
  return { n, w: CW, up: WIRE_Y, down: RH - WIRE_Y };
}

const clip = (s, n) => (s.length > n ? `${s.slice(0, n - 1)}…` : s);

function Contact({ e, x, y, on, sel, live, err }) {
  const c = x + CW / 2, cls = `plc-el${sel ? " is-sel" : ""}${err ? " is-err" : ""}`;
  const v = e.v ? live?.(e.v.trim().toLowerCase()) : null;
  const pw = on ? " is-on" : "";
  return (
    <g className={cls}>
      <rect className="plc-hit" x={x} y={y - 32} width={CW} height={RH - 4} rx="6" />
      <text className={`plc-name${e.v ? "" : " is-missing"}`} x={c} y={y - 17} textAnchor="middle">{clip(e.v || "name?", 15)}<title>{e.v}</title></text>
      {isCoil(e) ? (
        <>
          <line className={`plc-wire${pw}`} x1={x} y1={y} x2={c - 12} y2={y} />
          <line className={`plc-wire${pw}`} x1={c + 12} y1={y} x2={x + CW} y2={y} />
          <path className={`plc-sym${v?.v ? " is-on" : ""}`} d={`M${c - 7},${y - 12} Q${c - 17},${y} ${c - 7},${y + 12} M${c + 7},${y - 12} Q${c + 17},${y} ${c + 7},${y + 12}`} />
          <text className="plc-mark" x={c} y={y + 4.5} textAnchor="middle">{{ set: "S", rst: "R", ncoil: "/" }[e.t] || ""}</text>
        </>
      ) : (
        <>
          <line className={`plc-wire${e.inOn ? " is-on" : ""}`} x1={x} y1={y} x2={c - 8} y2={y} />
          <line className={`plc-wire${pw}`} x1={c + 8} y1={y} x2={x + CW} y2={y} />
          <path className={`plc-sym${pw}`} d={`M${c - 8},${y - 11} V${y + 11} M${c + 8},${y - 11} V${y + 11}`} />
          {e.t === "nc" && <line className={`plc-sym${pw}`} x1={c - 10} y1={y + 10} x2={c + 10} y2={y - 10} />}
          {(e.t === "pos" || e.t === "neg") && <text className="plc-mark" x={c} y={y + 4.5} textAnchor="middle">{e.t === "pos" ? "P" : "N"}</text>}
        </>
      )}
      {v && <text className={`plc-live${v.v ? " is-on" : ""}`} x={c} y={y + 24} textAnchor="middle">{liveText(v.v, v.type)}</text>}
    </g>
  );
}

function Box({ e, x, y, on, inOn, sel, live, err, blocks }) {
  const top = y - 12, rows = boxRows(e, blocks), h = BOX_HEAD + rows.length * LINE + 6;
  return (
    <g className={`plc-el${sel ? " is-sel" : ""}${err ? " is-err" : ""}`}>
      {e.inst !== undefined && (
        <text className={`plc-name${e.inst ? "" : " is-missing"}`} x={x + BOX_W / 2} y={top - 6} textAnchor="middle">{clip(e.inst || "name?", 22)}</text>
      )}
      <rect className={`plc-box${on ? " is-on" : ""}`} x={x} y={top} width={BOX_W} height={h} rx="5" />
      <path className="plc-boxhead" d={`M${x},${top + BOX_HEAD} V${top + 5} Q${x},${top} ${x + 5},${top} H${x + BOX_W - 5} Q${x + BOX_W},${top} ${x + BOX_W},${top + 5} V${top + BOX_HEAD} Z`} />
      <text className="plc-fn" x={x + BOX_W / 2} y={top + 15} textAnchor="middle">{clip(e.fn || "?", 20)}</text>
      <line className={`plc-wire${inOn ? " is-on" : ""}`} x1={x - 1} y1={y} x2={x} y2={y} />
      {rows.map(([dir, k], i) => {
        const txt = (dir === "in" ? e.in : e.out)?.[k] || "";
        const v = txt ? live?.(txt.trim().toLowerCase()) : null;
        const own = dir === "out" && !txt && e.inst ? live?.(`${e.inst}.${k}`.toLowerCase()) : null;
        const ty = top + BOX_HEAD + 13 + i * LINE;
        const isConst = /^([+-]?[\d.]|T#|TIME#|TRUE$|FALSE$)/i.test(txt);
        return (
          <g key={dir + k}>
            <text className="plc-port" x={x + 8} y={ty}>{dir === "out" ? `${k} →` : k}</text>
            <text className={`plc-arg${txt || dir === "out" ? "" : " is-missing"}`} x={x + BOX_W - 8} y={ty} textAnchor="end">
              {v && !isConst ? <><tspan className="plc-arg-dim">{clip(txt, 9)} </tspan><tspan className="plc-live">{liveText(v.v, v.type)}</tspan></>
                : own ? <tspan className="plc-live">{liveText(own.v, own.type)}</tspan> : clip(txt || (dir === "out" ? "" : "?"), 16)}
              <title>{txt}</title>
            </text>
          </g>
        );
      })}
    </g>
  );
}

/* Index of the first of the coils (or branches of coils) that end a series, -1 if none. */
function outputsFrom(ser) {
  const isOut = (n) => isCoil(n) || (n.t === "par" && elements(n).length > 0 && elements(n).some(isCoil));
  let i = ser.items.length;
  while (i > 0 && isOut(ser.items[i - 1])) i--;
  return i < ser.items.length ? i : -1;
}

/* ---- one rung ---- */

export function Rung({ rung, ri, count, blocks, selected, onSelect, onDelete, onDrop, onDragEl, readOnly, probe, live, errs, dragging, minW }) {
  const m = useMemo(() => measure(rung.logic, blocks), [rung.logic, blocks]);
  const out = [];
  const online = !!probe;
  let key = 0;
  const W = Math.max(m.w + 60, minW), y0 = m.up + 4, H = m.up + m.down + 8;
  const extra = W - 44 - m.w;                           // outputs stand at the right rail

  /* path is null when the whole rung is selected */
  const isSel = (path, index) => selected?.rung === ri && selected.path?.join() === path.join() && selected.index === index;

  const drop = (path, index, x, y, w = GAP) => {
    if (readOnly) return;
    const at = { rung: ri, path, index };
    out.push(
      <g key={`d${key++}`} className={`plc-drop${dragging ? " is-armed" : ""}${isSel(path, index) ? " is-over" : ""}`}
        onDragOver={(ev) => { ev.preventDefault(); ev.currentTarget.classList.add("is-over"); }}
        onDragLeave={(ev) => ev.currentTarget.classList.remove("is-over")}
        onDrop={(ev) => { ev.preventDefault(); ev.stopPropagation(); ev.currentTarget.classList.remove("is-over"); onDrop(at, ev); }}
        onClick={(ev) => { ev.stopPropagation(); onSelect({ rung: ri, path, index }); }}>
        <rect x={x} y={y - 20} width={w} height={40} rx="5" />
        <circle cx={x + w / 2} cy={y} r="4.5" />
      </g>
    );
  };
  const wire = (x1, y1, x2, y2, on) => out.push(<line key={`w${key++}`} className={`plc-wire${on ? " is-on" : ""}`} x1={x1} y1={y1} x2={x2} y2={y2} />);

  /* returns the power leaving the node */
  const draw = (k, x, y, path, pin) => {
    if (k.n.t === "ser") {
      let cx = x, p = pin;
      const end = x + k.w + (path.length ? 0 : extra), firstOut = path.length ? -1 : outputsFrom(k.n);
      k.kids.forEach((c, i) => {
        const gap = GAP + (i === firstOut ? extra : 0);
        wire(cx, y, cx + gap, y, p);
        drop(path, i, cx, y, gap);
        cx += gap;
        p = draw(c, cx, y, [...path, "items", i], p);
        cx += c.w;
      });
      wire(cx, y, end, y, p);
      drop(path, k.kids.length, cx, y, k.kids.length ? GAP : Math.max(GAP, end - x - 2));
      return p;
    }
    if (k.n.t === "par") {
      let by = y, any = false;
      const x1 = x + PAD, x2 = x + k.w - PAD;
      const ys = [], ps = [];
      k.kids.forEach((c, i) => {
        if (i > 0) by += k.kids[i - 1].down + c.up;
        const p = draw(c, x1, by, [...path, "branches", i], pin);
        wire(x1 + c.w, by, x2, by, p);
        ys.push(by);
        ps.push(p);
        any = any || p;
      });
      wire(x, y, x1, y, pin);
      wire(x2, y, x + k.w, y, any);
      for (let i = 1; i < ys.length; i++) {
        wire(x1, ys[i - 1], x1, ys[i], pin);
        wire(x2, ys[i - 1], x2, ys[i], ps.slice(i).some(Boolean));
      }
      return any;
    }
    const e = k.n, on = online ? !!probe(e.id) : false;
    const sel = isSel(path, undefined);
    const cover = e.t === "box" ? [x, y - 12, BOX_W, k.down + 12] : [x, y - 32, CW, RH - 4];
    out.push(
      <g key={e.id || `e${key++}`}>
        {e.t === "box" ? <Box e={e} x={x} y={y} on={on} inOn={pin} sel={sel} live={live} err={errs.has(e.id)} blocks={blocks} />
          : <Contact e={{ ...e, inOn: pin }} x={x} y={y} on={isCoil(e) ? pin : on} sel={sel} live={live} err={errs.has(e.id)} />}
        <foreignObject x={cover[0]} y={cover[1]} width={cover[2]} height={cover[3]}>
          <div className="plc-grab" draggable={!readOnly} title={elementHint(e, blocks)}
            onDragStart={(ev) => { ev.dataTransfer.setData("text/plain", e.id || "x"); ev.dataTransfer.effectAllowed = "move"; onDragEl({ rung: ri, path }); }}
            onDragEnd={() => onDragEl(null)}
            onClick={(ev) => { ev.stopPropagation(); onSelect({ rung: ri, path }); }} />
        </foreignObject>
      </g>
    );
    return online ? (isCoil(e) ? pin : on) : false;
  };

  const p = draw(m, 34, y0, [], online);
  if (extra === 0) wire(34 + m.w, y0, W - 10, y0, p);
  const rsel = selected?.rung === ri && selected.path == null;
  return (
    <div className={`plc-rung${rung.disabled ? " is-off" : ""}${rsel ? " is-sel" : ""}${errs.has(`r${ri + 1}`) ? " is-err" : ""}`} data-rung={ri}>
      <div className="plc-rungside">
        <button type="button" className="plc-rungno" title="Select rung" aria-label={`Rung ${ri + 1} of ${count}`} onClick={() => onSelect({ rung: ri, path: null })}>{ri + 1}</button>
        {!readOnly && <button type="button" className="plc-rungdel" title={`Delete rung ${ri + 1}`} aria-label={`Delete rung ${ri + 1}`} onClick={() => onDelete(ri)}><i className="bi bi-trash" /></button>}
      </div>
      <div className="plc-rungbody">
        {(rung.comment || rung.disabled) && (
          <div className="plc-comment">{rung.disabled && <span className="badge text-bg-secondary me-2">disabled</span>}{rung.comment}</div>
        )}
        <div className="plc-svgwrap">
          <svg width={W} height={H} role="img" aria-label={`Rung ${ri + 1}`} onClick={() => onSelect({ rung: ri, path: null })}>
            <line className={`plc-rail${online ? " is-on" : ""}`} x1="34" y1="0" x2="34" y2={H} />
            <line className="plc-rail" x1={W - 10} y1="0" x2={W - 10} y2={H} />
            {out}
          </svg>
        </div>
      </div>
    </div>
  );
}

/* ---- toolbar icons ---- */

function Icon({ t }) {
  const coil = isCoil({ t });
  return (
    <svg width="30" height="18" viewBox="0 0 30 18" aria-hidden="true" className="plc-icon">
      <path d={coil ? "M0,9 H8 M22,9 H30 M12,2 Q6,9 12,16 M18,2 Q24,9 18,16" : "M0,9 H10 M20,9 H30 M10,2 V16 M20,2 V16"} />
      {(t === "nc" || t === "ncoil") && <path d="M11,15 L19,3" />}
      {{ pos: "P", neg: "N", set: "S", rst: "R" }[t] && <text x="15" y="12.5" textAnchor="middle">{{ pos: "P", neg: "N", set: "S", rst: "R" }[t]}</text>}
    </svg>
  );
}

function Operand({ label, value, onChange, hint, listId, autoFocus, readOnly }) {
  return (
    <label className="plc-operand">
      <span>{label}</span>
      <input className="form-control form-control-sm font-monospace" list={listId} value={value} placeholder={hint} spellCheck="false" readOnly={readOnly}
        autoFocus={autoFocus} autoCapitalize="off" autoCorrect="off" onChange={(ev) => onChange(ev.target.value)} />
    </label>
  );
}

export default function LadderEditor({ unit, onChange, readOnly, project, names, diags, probe, live, goto, declare }) {
  const rungs = unit.rungs || [];
  const [group, setGroup] = useState(0);
  const [selected, setSelected] = useState(null);       // { rung, path } element | { rung, path: null } rung | { rung, path, index } gap
  const [drag, setDrag] = useState(null);               // { rung, path } | { def }
  const [copied, setCopied] = useState(null);
  const root = useRef(null);
  const [width, setWidth] = useState(600);
  const blocks = project.blocks;

  useEffect(() => {
    const ro = new ResizeObserver((e) => setWidth(Math.max(320, Math.floor(e[0].contentRect.width) - 62)));
    ro.observe(root.current);
    return () => ro.disconnect();
  }, []);

  const errs = useMemo(() => {
    const s = new Set();
    for (const d of diags || []) if (d.sev === "error") s.add(d.elem || `r${d.line}`);
    return s;
  }, [diags]);

  const set = (next) => onChange({ ...unit, rungs: next });
  const setRung = (i, fn) => set(rungs.map((r, k) => (k === i ? fn(r) : r)));
  const picked = selected?.path && selected.index == null && rungs[selected.rung] ? nodeAt(rungs[selected.rung], selected.path) : null;
  const selNode = picked?.id ? picked : null;
  const ri = selected && selected.rung < rungs.length ? selected.rung : rungs.length - 1;

  useEffect(() => {
    if (!goto) return;
    const f = goto.elem ? findElement(rungs, goto.elem) : null;
    const to = f || (goto.line >= 1 && goto.line <= rungs.length ? { rung: goto.line - 1, path: null } : null);
    if (!to) return;
    setSelected(to);
    root.current?.querySelector(`[data-rung="${to.rung}"]`)?.scrollIntoView({ block: "center", behavior: "smooth" });
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [goto]);

  const insert = (node) => {
    if (readOnly) return;
    let list = rungs, r = ri;
    if (list.length === 0) { list = [newRung()]; r = 0; }
    /* the selected place may be gone, for example after undo */
    const gap = selected?.index != null && nodeAt(list[r], selected.path)?.t === "ser";
    const el = selNode && insertPoint(list[r], selected.path);
    const pt = gap ? { path: selected.path, index: selected.index } : el || insertPoint(list[r], null);
    const next = list.map((x, i) => (i === r ? insertInto(x, pt.path, pt.index, node) : x));
    set(next);
    const path = [...pt.path, "items", pt.index];
    setSelected({ rung: r, path });
  };
  const dropAt = (to) => {
    if (!drag || readOnly) return;
    if (drag.def) {
      setRung(to.rung, (r) => insertInto(r, to.path, to.index, makeElement(drag.def)));
      setSelected({ rung: to.rung, path: [...to.path, "items", to.index] });
    } else {
      set(moveNode(rungs, drag, to));
      setSelected(null);
    }
    setDrag(null);
  };
  const deleteRung = (i) => {
    if (readOnly || !rungs[i]) return;
    set(rungs.filter((_, k) => k !== i));
    setSelected(null);
  };
  const remove = () => {
    if (readOnly || !selected) return;
    const empty = selected.index != null && rungs[selected.rung]?.logic.items.length === 0;
    if (selected.path === null || empty) deleteRung(selected.rung);
    else if (selNode) {
      setRung(selected.rung, (r) => removeAt(r, selected.path));
      setSelected({ rung: selected.rung, path: null });
    }
  };
  const moveRung = (d) => {
    const to = ri + d;
    if (to < 0 || to >= rungs.length) return;
    const n = rungs.slice();
    [n[ri], n[to]] = [n[to], n[ri]];
    set(n);
    setSelected({ rung: to, path: null });
  };
  const addRung = () => {
    const n = rungs.slice();
    const i = rungs.length ? ri + 1 : 0;
    n.splice(i, 0, newRung());
    set(n);
    setSelected({ rung: i, path: null });
  };
  const copy = () => {
    if (selNode) setCopied({ node: selNode });
    else if (selected?.path === null && rungs[selected.rung]) setCopied({ rung: rungs[selected.rung] });
  };
  const paste = () => {
    if (!copied || readOnly) return;
    if (copied.node) insert(freshIds(copied.node));
    else {
      const n = rungs.slice(), i = rungs.length ? ri + 1 : 0;
      n.splice(i, 0, { ...copied.rung, id: newRung().id, logic: freshIds(copied.rung.logic) });
      set(n);
      setSelected({ rung: i, path: null });
    }
  };
  const onKey = (ev) => {
    if (/^(INPUT|SELECT|TEXTAREA)$/.test(ev.target.tagName)) return;
    const mod = ev.ctrlKey || ev.metaKey;
    if (ev.key === "Delete" || ev.key === "Backspace") { ev.preventDefault(); remove(); }
    else if (mod && ev.key === "c") copy();
    else if (mod && ev.key === "x") { copy(); remove(); }
    else if (mod && ev.key === "v") paste();
    else if (ev.key === "Escape") setSelected(null);
    else if (ev.key === "ArrowLeft" || ev.key === "ArrowRight") {
      const all = elements(rungs[ri]?.logic);
      if (!all.length) return;
      const i = selNode ? all.findIndex((e) => e.id === selNode.id) + (ev.key === "ArrowRight" ? 1 : -1) : 0;
      if (i >= 0 && i < all.length) { ev.preventDefault(); setSelected(findElement(rungs, all[i].id)); }
    } else if (ev.key === "ArrowUp" || ev.key === "ArrowDown") {
      const r = ri + (ev.key === "ArrowDown" ? 1 : -1);
      if (r >= 0 && r < rungs.length) { ev.preventDefault(); setSelected({ rung: r, path: null }); }
    }
  };

  const change = (fn) => setRung(selected.rung, (r) => replaceAt(r, selected.path, fn));
  const def = selNode?.t === "box" ? boxDef(selNode.fn, blocks) : null;
  const parAt = selected?.path ? parentPar(selected.path) : null;
  const par = parAt && nodeAt(rungs[selected.rung], parAt)?.t === "par" ? parAt : null;
  const ownBlocks = blocks.filter((b) => b.name !== unit.name);
  const items = GROUPS[group] ? GROUPS[group].items : ownBlocks.map((b) => boxDef(b.name, blocks));
  const isDeclared = selNode?.inst && (unit.vars || []).some((v) => v.name.toLowerCase() === selNode.inst.trim().toLowerCase());

  return (
    <div className="plc-ladder" ref={root} tabIndex={-1} onKeyDown={onKey}>
      {!readOnly && (
        <div className="plc-tools">
          <div className="plc-groups" role="tablist">
            {[...GROUPS, { name: "Own blocks" }].map((g, i) => (
              <button key={g.name} type="button" role="tab" aria-selected={i === group} className={i === group ? "active" : ""} onClick={() => setGroup(i)}>{g.name}</button>
            ))}
          </div>
          <div className="plc-palette">
            <button type="button" className="plc-tool" onClick={addRung} title="Add a rung after the selected one"><i className="bi bi-plus-lg" /> Rung</button>
            <button type="button" className="plc-tool" disabled={!selNode} title="Branch around the selected element" onClick={() => { setRung(selected.rung, (r) => addBranch(r, selected.path)); setSelected({ rung: selected.rung, path: [...selected.path, "branches", 1], index: 0 }); }}>
              <i className="bi bi-diagram-2" /> Branch</button>
            <button type="button" className="plc-tool" disabled={!par} title="Another level for this branch" onClick={() => { const n = nodeAt(rungs[selected.rung], par).branches.length; setRung(selected.rung, (r) => addLevel(r, par)); setSelected({ rung: selected.rung, path: [...par, "branches", n], index: 0 }); }}>
              <i className="bi bi-layers" /> Level</button>
            <span className="plc-sep" />
            {items.map((d) => (
              <button key={d.t === "box" ? d.fn : d.t} type="button" className="plc-tool" title={d.hint} draggable
                onDragStart={(ev) => { ev.dataTransfer.setData("text/plain", d.fn || d.t); ev.dataTransfer.effectAllowed = "copyMove"; setDrag({ def: d }); }}
                onDragEnd={() => setDrag(null)} onClick={() => insert(makeElement(d))}>
                {d.t === "box" ? d.fn : <Icon t={d.t} />}
              </button>
            ))}
            {!items.length && <span className="text-secondary small px-2">No own blocks yet. Add one on the left.</span>}
          </div>
        </div>
      )}

      <div className="plc-inspector">
        {selNode ? (
          <>
            <span className="plc-kind" title={elementHint(selNode, blocks)}>{selNode.t === "box" ? selNode.fn : <Icon t={selNode.t} />}</span>
            {selNode.t === "box" ? (
              <>
                {selNode.inst !== undefined && (
                  <>
                    <Operand key={`i${selNode.id}`} label="Name" value={selNode.inst} hint="t1" readOnly={readOnly} autoFocus={!readOnly && !selNode.inst}
                      onChange={(v) => change((n) => ({ ...n, inst: v }))} />
                    {!readOnly && selNode.inst.trim() && !isDeclared && (
                      <button type="button" className="btn btn-outline-primary btn-sm" onClick={() => declare(selNode.inst.trim(), def.fn)}>Declare {selNode.inst.trim()}</button>
                    )}
                  </>
                )}
                {def.ins.map(([k, hint, optional]) => (
                  <Operand key={selNode.id + k} label={k} value={selNode.in?.[k] || ""} hint={optional ? `${hint} (optional)` : hint} listId="plc-read" readOnly={readOnly}
                    autoFocus={!readOnly && selNode.inst === undefined && k === def.ins[0][0] && !selNode.in?.[k]}
                    onChange={(v) => change((n) => ({ ...n, in: { ...n.in, [k]: v } }))} />
                ))}
                {def.outs.map(([k]) => (
                  <Operand key={selNode.id + k} label={`${k} →`} value={selNode.out?.[k] || ""} hint={k === "OUT" ? "variable" : "variable (optional)"} listId="plc-write" readOnly={readOnly}
                    onChange={(v) => change((n) => ({ ...n, out: { ...n.out, [k]: v } }))} />
                ))}
              </>
            ) : (
              <>
                {!readOnly && (
                  <select className="form-select form-select-sm w-auto" aria-label="Kind" value={selNode.t} onChange={(ev) => change((n) => ({ ...n, t: ev.target.value }))}>
                    {(isCoil(selNode) ? [["coil", "Coil"], ["ncoil", "Negated coil"], ["set", "Set"], ["rst", "Reset"]]
                      : [["no", "Normally open"], ["nc", "Normally closed"], ["pos", "Rising edge"], ["neg", "Falling edge"]]).map(([v, l]) => <option key={v} value={v}>{l}</option>)}
                  </select>
                )}
                <Operand key={selNode.id} label={isCoil(selNode) ? "Output" : "Input"} value={selNode.v || ""} hint={isCoil(selNode) ? "io.do1" : "io.di1"} readOnly={readOnly}
                  listId={isCoil(selNode) ? "plc-write" : "plc-read"} autoFocus={!readOnly && !selNode.v} onChange={(v) => change((n) => ({ ...n, v }))} />
              </>
            )}
            {!readOnly && <button type="button" className="btn btn-outline-danger btn-sm ms-auto" title="Delete (Del)" aria-label="Delete element" onClick={remove}><i className="bi bi-trash" /></button>}
          </>
        ) : selected && rungs[selected.rung] && selected.path === null ? (
          <>
            <span className="plc-kind">Rung {selected.rung + 1}</span>
            <label className="plc-operand flex-grow-1"><span>Comment</span>
              <input className="form-control form-control-sm" maxLength={200} value={rungs[selected.rung].comment || ""} readOnly={readOnly}
                onChange={(ev) => setRung(selected.rung, (r) => ({ ...r, comment: ev.target.value }))} />
            </label>
            {!readOnly && (
              <span className="btn-group btn-group-sm">
                <button type="button" className="btn btn-outline-secondary" title="Move up" aria-label="Move rung up" disabled={ri === 0} onClick={() => moveRung(-1)}><i className="bi bi-arrow-up" /></button>
                <button type="button" className="btn btn-outline-secondary" title="Move down" aria-label="Move rung down" disabled={ri === rungs.length - 1} onClick={() => moveRung(1)}><i className="bi bi-arrow-down" /></button>
                <button type="button" className="btn btn-outline-secondary" title={rungs[ri].disabled ? "Enable" : "Disable"} onClick={() => setRung(ri, (r) => ({ ...r, disabled: !r.disabled }))}>
                  <i className={`bi ${rungs[ri].disabled ? "bi-eye" : "bi-eye-slash"}`} /></button>
                <button type="button" className="btn btn-outline-secondary" title="Copy" aria-label="Copy rung" onClick={copy}><i className="bi bi-copy" /></button>
                <button type="button" className="btn btn-outline-danger" title="Delete" aria-label="Delete rung" onClick={remove}><i className="bi bi-trash" /></button>
              </span>
            )}
          </>
        ) : (
          <>
          <span className="text-secondary small align-self-center">
            {readOnly ? "Click an element to see its details." : selected?.index != null ? "Choose an element above to insert it here." : "Click an element or a rung number to edit it. Drag elements onto a wire."}
          </span>
          {!readOnly && selected?.index != null && rungs[selected.rung] && (
            <button type="button" className="btn btn-outline-danger btn-sm ms-auto" onClick={() => deleteRung(selected.rung)}><i className="bi bi-trash me-1" />Delete rung {selected.rung + 1}</button>
          )}
          </>
        )}
        {copied && !readOnly && <button type="button" className={`btn btn-outline-secondary btn-sm${selNode || selected?.path === null ? "" : " ms-auto"}`} title="Paste" aria-label="Paste" onClick={paste}><i className="bi bi-clipboard" /></button>}
      </div>
      <datalist id="plc-read">{names.map((n) => <option key={n.name} value={n.name}>{n.detail}</option>)}</datalist>
      <datalist id="plc-write">{names.filter((n) => n.write).map((n) => <option key={n.name} value={n.name}>{n.detail}</option>)}</datalist>

      <div className="plc-rungs" onDragEnd={() => setDrag(null)}>
        {rungs.map((r, i) => (
          <Rung key={r.id || i} rung={r} ri={i} count={rungs.length} blocks={blocks} selected={selected} onSelect={setSelected} onDelete={deleteRung} onDrop={dropAt} onDragEl={setDrag}
            readOnly={readOnly} probe={probe} live={live} errs={errs} dragging={!!drag} minW={width} />
        ))}
        {!readOnly && <button type="button" className="plc-addrung" onClick={() => { setSelected({ rung: rungs.length, path: null }); set([...rungs, newRung()]); }}><i className="bi bi-plus-lg me-1" />Add rung</button>}
      </div>
    </div>
  );
}
