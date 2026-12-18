import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { deletePicture, getPictures, getScreens, loadPicture, saveScreens, uploadPicture } from "../api/screens.js";
import { useTags } from "../hooks/useTags.js";
import {
  CANVAS_H, CANVAS_W, LOOK, MAX_OBJECTS, MAX_PAGES, TYPES, TYPE_OF, clampBox, errorPlace, newObject,
  objectProblems, pictureFromFile, pictureName, pictureToImageData, problems, toDocument,
} from "../domain/screens.js";
import ScreenObject from "../components/screens/ScreenObject.jsx";
import ObjectSettings from "../components/screens/ObjectSettings.jsx";
import Dialog from "../components/plc/Dialog.jsx";
import "../styles/screens.css";

/*
 * Configuration > Screens (design 05) --- the user's own pages for the display.
 * Pages on top; toolbox left (drag onto the canvas, or click); the canvas at the
 * display's size (716 x 400) with live values; the selected object's settings right.
 * Arrow keys move the selected object by 1 pixel, with Shift by 10; Del removes it.
 * Preview draws the page as the display does. Save to device sends all pages
 * (POST /api/screens); the device checks them again and the display shows them within a
 * second. Pictures are converted here and stored on the device at once.
 */

let _id = 0;
const withIds = (pages) => pages.map((p) => ({ ...p, objects: p.objects.map((o) => ({ ...o, _id: ++_id })) }));
const docText = (pages) => JSON.stringify(toDocument(pages));
const SNAP = 6;
const PAGE_BAR = 40;

function snapBox(b, mode) {
  if (Math.abs(b.x) < SNAP) { if (mode === "resize") b.w += b.x; b.x = 0; }
  if (Math.abs(b.y) < SNAP) { if (mode === "resize") b.h += b.y; b.y = 0; }
  if (Math.abs(b.x + b.w - CANVAS_W) < SNAP) { if (mode === "resize") b.w = CANVAS_W - b.x; else b.x = CANVAS_W - b.w; }
  if (Math.abs(b.y + b.h - CANVAS_H) < SNAP) { if (mode === "resize") b.h = CANVAS_H - b.y; else b.y = CANVAS_H - b.h; }
  return b;
}

/* Width available for the canvas -> scale (never above 1). */
function useScale(ref) {
  const [scale, setScale] = useState(1);
  useEffect(() => {
    if (!ref.current) return undefined;
    const ro = new ResizeObserver(([e]) => setScale(Math.min(1, e.contentRect.width / CANVAS_W)));
    ro.observe(ref.current);
    return () => ro.disconnect();
  }, [ref]);
  return scale;
}

/* Samples of the trend tags, one a second, as the display keeps them (10 minutes). */
function useHistory(tags, ids) {
  const hist = useRef({});
  useEffect(() => {
    if (!tags) return;
    const byId = Object.fromEntries(tags.map((t) => [t.id, t]));
    for (const id of ids) {
      const t = byId[id];
      const v = t && t.quality === "good" && typeof t.value === "number" ? t.value : t?.type === "bool" && t.quality === "good" ? Number(!!t.value) : null;
      const h = hist.current[id] || (hist.current[id] = []);
      h.push(v);
      if (h.length > 600) h.splice(0, h.length - 600);
    }
  }, [tags, ids]);
  return hist.current;
}

export default function Screens() {
  const [pages, setPages] = useState(null);
  const [cleanText, setCleanText] = useState("");
  const [loadErr, setLoadErr] = useState("");
  const [fileErr, setFileErr] = useState("");
  const [cur, setCur] = useState(0);
  const [sel, setSel] = useState(-1);
  const [preview, setPreview] = useState(false);
  const [busy, setBusy] = useState(false);
  const [msg, setMsg] = useState(null);
  const [ask, setAsk] = useState(null);
  const [pics, setPics] = useState({ pictures: [], usedBytes: 0, maxTotal: 8 << 20 });
  const [picUrls, setPicUrls] = useState({});
  const { tags } = useTags(1000);
  const wrap = useRef(null);
  const scale = useScale(wrap);
  const drag = useRef(null);

  const tagsById = useMemo(() => Object.fromEntries((tags || []).map((t) => [t.id, t])), [tags]);
  const picNames = useMemo(() => pics.pictures.map((p) => p.name), [pics]);
  const plcRunning = tagsById["plc.running"]?.quality === "good" && !!tagsById["plc.running"]?.value;

  /* ---- load --------------------------------------------------------------------- */
  const reloadPictures = useCallback(async () => {
    try { setPics(await getPictures()); } catch { /* the list stays; the save says what is missing */ }
  }, []);
  useEffect(() => {
    (async () => {
      try {
        const r = await getScreens();
        const p = withIds(r.pages || []);
        setPages(p);
        setCleanText(docText(p));
        setFileErr(r.fileError || "");
      } catch (e) {
        setLoadErr(e.message);
      }
    })();
    reloadPictures();
  }, [reloadPictures]);

  const page = pages?.[cur];
  const objs = page?.objects || [];
  const selObj = sel >= 0 ? objs[sel] : null;
  const dirty = pages != null && docText(pages) !== cleanText;
  const allProblems = useMemo(() => (pages ? problems(pages, tags ? tagsById : {}, picNames) : []), [pages, tags, tagsById, picNames]);
  const pageProblems = allProblems.filter((x) => x.page === cur);

  /* pictures used on this page, loaded once each */
  useEffect(() => {
    for (const o of objs) {
      if (o.type !== "picture" || !o.picture || o.picture in picUrls || !picNames.includes(o.picture)) continue;
      setPicUrls((u) => ({ ...u, [o.picture]: null }));
      loadPicture(o.picture).then((b) => {
        const img = pictureToImageData(b);
        let url = null;
        if (img) {
          const c = document.createElement("canvas");
          c.width = img.width;
          c.height = img.height;
          c.getContext("2d").putImageData(img, 0, 0);
          url = c.toDataURL();
        }
        setPicUrls((u) => ({ ...u, [o.picture]: url }));
      }).catch(() => setPicUrls((u) => { const n = { ...u }; delete n[o.picture]; return n; }));
    }
  }, [objs, picUrls, picNames]);

  const trendIds = useMemo(() => [...new Set((pages || []).flatMap((p) => p.objects.filter((o) => o.type === "trend").flatMap((o) => o.tags || [])).filter(Boolean))], [pages]);
  const hist = useHistory(tags, trendIds);

  /* an error about pages that are now back as on the device is past */
  useEffect(() => { if (!dirty) setMsg((m) => (m?.kind === "danger" ? null : m)); }, [dirty]);

  /* ---- unsaved changes: asked before leaving ----------------------------------- */
  useEffect(() => {
    if (!dirty) return undefined;
    const warn = (ev) => { ev.preventDefault(); ev.returnValue = ""; };
    const click = (ev) => {
      const a = ev.target.closest?.("a[href]");
      if (!a || a.target === "_blank" || a.getAttribute("href").startsWith("#")) return;
      if (new URL(a.href, location.href).pathname === location.pathname) return;
      if (!window.confirm("The pages have changes that are not saved on the device. Leave and lose them?")) { ev.preventDefault(); ev.stopPropagation(); }
    };
    window.addEventListener("beforeunload", warn);
    document.addEventListener("click", click, true);
    return () => { window.removeEventListener("beforeunload", warn); document.removeEventListener("click", click, true); };
  }, [dirty]);

  /* ---- changes -------------------------------------------------------------------- */
  const setObjs = useCallback((fn) => setPages((ps) => ps.map((p, i) => (i === cur ? { ...p, objects: fn(p.objects) } : p))), [cur]);
  const patchObj = useCallback((k, patch) => setObjs((os) => os.map((o, i) => (i === k ? { ...o, ...patch } : o))), [setObjs]);

  const addObject = (type, x, y) => {
    if (objs.length >= MAX_OBJECTS) { setMsg({ kind: "warning", text: `At most ${MAX_OBJECTS} objects on a page.` }); return; }
    const o = { ...newObject(type, x, y), _id: ++_id };
    setObjs((os) => [...os, o]);
    setSel(objs.length);
  };
  const removeObj = (k) => { setObjs((os) => os.filter((_, i) => i !== k)); setSel(-1); };
  const moveObjTo = (k, front) => {
    setObjs((os) => { const o = os[k], rest = os.filter((_, i) => i !== k); return front ? [...rest, o] : [o, ...rest]; });
    setSel(front ? objs.length - 1 : 0);
  };

  const showPage = (i) => { setCur(i); setSel(-1); };
  const addPage = () => {
    if (pages.length >= MAX_PAGES) return;
    let n = pages.length + 1;
    while (pages.some((p) => p.name === `Page ${n}`)) n++;
    const at = pages.length ? cur + 1 : 0;
    setPages((ps) => [...ps.slice(0, at), { name: `Page ${n}`, objects: [] }, ...ps.slice(at)]);
    showPage(at);
  };
  const movePage = (d) => {
    const j = cur + d;
    if (j < 0 || j >= pages.length) return;
    setPages((ps) => { const n = [...ps]; [n[cur], n[j]] = [n[j], n[cur]]; return n; });
    setCur(j);
  };
  const deletePage = () => {
    setAsk({
      title: "Delete page",
      text: `Delete page "${page.name}"${objs.length ? ` with its ${objs.length} object${objs.length === 1 ? "" : "s"}` : ""}? The display keeps it until you save.`,
      label: "Delete page", kind: "danger",
      run: () => { setPages((ps) => ps.filter((_, i) => i !== cur)); setCur(Math.max(0, Math.min(cur, pages.length - 2))); setSel(-1); },
    });
  };

  /* ---- pointer: move and resize on the canvas ------------------------------------------ */
  const down = (ev, k, mode) => {
    if (preview || ev.button !== 0) return;
    ev.preventDefault();
    ev.stopPropagation();
    setSel(k);
    const o = objs[k];
    drag.current = { k, mode, sx: ev.clientX, sy: ev.clientY, b: { x: o.x, y: o.y, w: o.w, h: o.h } };
    ev.currentTarget.setPointerCapture(ev.pointerId);
  };
  const move = (ev) => {
    const d = drag.current;
    if (!d) return;
    const dx = (ev.clientX - d.sx) / scale, dy = (ev.clientY - d.sy) / scale;
    let b = { ...d.b };
    if (d.mode === "move") { b.x += dx; b.y += dy; } else { b.w = Math.min(b.w + dx, CANVAS_W - b.x); b.h = Math.min(b.h + dy, CANVAS_H - b.y); }
    b = clampBox(snapBox(b, d.mode));
    patchObj(d.k, b);
  };
  const up = () => { drag.current = null; };

  /* ---- keys: arrows move, Del removes, Esc deselects -------------------------------------- */
  useEffect(() => {
    const key = (ev) => {
      if (preview || sel < 0 || !selObj || ask) return;
      const tag = ev.target.tagName;
      if (tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT" || ev.target.isContentEditable) return;
      const step = ev.shiftKey ? 10 : 1;
      const d = { ArrowLeft: [-step, 0], ArrowRight: [step, 0], ArrowUp: [0, -step], ArrowDown: [0, step] }[ev.key];
      if (d) { ev.preventDefault(); patchObj(sel, clampBox({ x: selObj.x + d[0], y: selObj.y + d[1], w: selObj.w, h: selObj.h })); }
      else if (ev.key === "Delete") { ev.preventDefault(); removeObj(sel); }
      else if (ev.key === "Escape") setSel(-1);
    };
    window.addEventListener("keydown", key);
    return () => window.removeEventListener("keydown", key);
  });

  /* ---- pictures --------------------------------------------------------------------- */
  const upload = async (file) => {
    const o = selObj;
    const { bytes } = await pictureFromFile(file, o.w, o.h);
    const name = pictureName(file.name, picNames);
    await uploadPicture(name, bytes);
    setPicUrls((u) => { const n = { ...u }; delete n[name]; return n; });
    await reloadPictures();
    return name;
  };
  const removePicture = (name) => {
    const used = (pages || []).findIndex((p) => p.objects.some((o) => o.type === "picture" && o.picture === name));
    if (used >= 0) { setMsg({ kind: "warning", text: `Page "${pages[used].name}" uses the picture ${name}; remove it there first.` }); return; }
    setAsk({
      title: "Delete picture", text: `Delete the picture ${name} from the device? This cannot be undone.`, label: "Delete picture", kind: "danger",
      run: async () => {
        try { await deletePicture(name); await reloadPictures(); } catch (e) { setMsg({ kind: "danger", text: e.message }); }
      },
    });
  };

  /* ---- save --------------------------------------------------------------------------- */
  const save = async () => {
    setMsg(null);
    if (allProblems.length) {
      const first = allProblems[0];
      if (first.page >= 0) { setCur(first.page); setSel(first.index); }
      setPreview(false);
      setMsg({ kind: "danger", text: `Not saved: ${allProblems.length} problem${allProblems.length === 1 ? "" : "s"}; the first is selected.` });
      return;
    }
    setBusy(true);
    try {
      const r = await saveScreens(toDocument(pages));
      setCleanText(docText(withIds(r.pages || [])));
      setFileErr("");
      setMsg({ kind: "success", text: `Saved: ${pages.length} page${pages.length === 1 ? "" : "s"}. The display shows them within a second.` });
    } catch (e) {
      let text = e.message.replace(/^HTTP \d+ on \/screens: /, "");
      const at = errorPlace(text);
      if (at && at.page < pages.length) {
        setCur(at.page);
        setSel(at.index);
        setPreview(false);
        /* "pages[0].objects[9].tag: why" -> 'Page "Pump station 1", Button "Reset count": why' */
        const o = pages[at.page].objects[at.index];
        const what = o ? `, ${TYPE_OF[o.type]?.name || o.type}${o.label || o.text ? ` "${o.label || o.text}"` : ""}` : "";
        text = `Page "${pages[at.page].name}"${what}: ${text.replace(/^pages\[\d+\](\.objects\[\d+\])?(\.[a-zA-Z]+)?:\s*/, "")}`;
      }
      setMsg({ kind: "danger", text: `Not saved: ${text}` });
    } finally {
      setBusy(false);
    }
  };

  /* ---- drawing -------------------------------------------------------------------------- */
  if (loadErr) return <div className="alert alert-danger">The pages could not be loaded: {loadErr}</div>;
  if (!pages) return <div className="text-secondary small">Loading…</div>;

  const objProblems = (k) => pageProblems.filter((x) => x.index === k);
  const canvasH = CANVAS_H + (preview ? PAGE_BAR : 0);

  return (
    <div className="scr-page">
      {fileErr && <div className="alert alert-warning py-2 small">The file on the device could not be read ({fileErr}). The display keeps showing what it had; saving here replaces the file.</div>}

      {/* pages */}
      <div className="mdcu-card mb-3 py-2">
        <div className="d-flex flex-wrap align-items-center gap-2">
          <select className="form-select form-select-sm w-auto" value={pages.length ? cur : ""} disabled={!pages.length} onChange={(e) => showPage(Number(e.target.value))}>
            {!pages.length && <option value="">No pages yet</option>}
            {pages.map((p, i) => <option key={i} value={i}>{i + 1}. {p.name || "(no name)"}</option>)}
          </select>
          {page && (
            <input className={`form-control form-control-sm w-auto ${allProblems.some((x) => x.page === cur && x.field === "name") ? "is-invalid" : ""}`} value={page.name} maxLength={32} placeholder="Page name"
              title="Page name" onChange={(e) => setPages((ps) => ps.map((p, i) => (i === cur ? { ...p, name: e.target.value } : p)))} />
          )}
          <button type="button" className="btn btn-outline-secondary btn-sm" disabled={pages.length >= MAX_PAGES} onClick={addPage}><i className="bi bi-plus-lg me-1" />Add page</button>
          <button type="button" className="btn btn-outline-secondary btn-sm" title="Move the page up" disabled={!page || cur === 0} onClick={() => movePage(-1)}><i className="bi bi-arrow-up" /></button>
          <button type="button" className="btn btn-outline-secondary btn-sm" title="Move the page down" disabled={!page || cur >= pages.length - 1} onClick={() => movePage(1)}><i className="bi bi-arrow-down" /></button>
          <button type="button" className="btn btn-outline-danger btn-sm" title="Delete the page" disabled={!page} onClick={deletePage}><i className="bi bi-trash" /></button>
          <span className="small text-secondary">{pages.length} of {MAX_PAGES} pages</span>
          <div className="ms-auto d-flex align-items-center gap-2">
            <span className={`small ${dirty ? "text-warning" : "text-secondary"}`}>{dirty ? "Changes not saved" : "Saved on the device"}</span>
            <div className="btn-group btn-group-sm">
              <button type="button" className={`btn ${!preview ? "btn-secondary" : "btn-outline-secondary"}`} onClick={() => setPreview(false)}><i className="bi bi-pencil me-1" />Edit</button>
              <button type="button" className={`btn ${preview ? "btn-secondary" : "btn-outline-secondary"}`} disabled={!page} onClick={() => { setPreview(true); setSel(-1); }}><i className="bi bi-eye me-1" />Preview</button>
            </div>
            <button type="button" className="btn btn-primary btn-sm" disabled={busy || !dirty} onClick={save}>
              {busy ? <span className="spinner-border spinner-border-sm me-1" /> : <i className="bi bi-upload me-1" />}Save to device
            </button>
          </div>
        </div>
        {msg && <div className={`alert alert-${msg.kind} py-1 px-2 small mt-2 mb-0 d-flex`}><span className="flex-grow-1">{msg.text}</span><button type="button" className="btn-close btn-sm" aria-label="Close" onClick={() => setMsg(null)} /></div>}
      </div>

      {!page ? (
        <div className="mdcu-card text-center py-5">
          <div className="mb-2">No pages yet. The display says "No screens set up".</div>
          <button type="button" className="btn btn-primary btn-sm" onClick={addPage}><i className="bi bi-plus-lg me-1" />Add the first page</button>
        </div>
      ) : (
        <div className="scr-grid">
          {/* toolbox */}
          <div className="mdcu-card scr-tools">
            <div className="mdcu-stat-label mb-2">Objects</div>
            {TYPES.map((t) => (
              <button key={t.type} type="button" className="scr-tool" disabled={preview} draggable={!preview}
                title={`Drag onto the canvas, or click to add (${objs.length} of ${MAX_OBJECTS})`}
                onDragStart={(e) => { e.dataTransfer.setData("text/x-screens-type", t.type); e.dataTransfer.effectAllowed = "copy"; }}
                onClick={() => addObject(t.type, 8 + (objs.length % 10) * 12, 8 + (objs.length % 10) * 12)}>
                <i className={`bi ${t.icon}`} /><span>{t.name}</span>
              </button>
            ))}
            <div className="small text-secondary mt-2">{objs.length} of {MAX_OBJECTS} on this page</div>
          </div>

          {/* canvas */}
          <div className="scr-center" ref={wrap}>
            <div style={{ width: CANVAS_W * scale, height: canvasH * scale }}>
              <div className={`scr-canvas ${preview ? "preview" : ""}`} style={{ width: CANVAS_W, height: canvasH, transform: `scale(${scale})`, background: LOOK.bg }}
                onPointerDown={() => !preview && setSel(-1)} onPointerMove={move} onPointerUp={up} onPointerCancel={up}
                onDragOver={(e) => { if (!preview && e.dataTransfer.types.includes("text/x-screens-type")) { e.preventDefault(); e.dataTransfer.dropEffect = "copy"; } }}
                onDrop={(e) => {
                  const type = e.dataTransfer.getData("text/x-screens-type");
                  if (!type || preview) return;
                  e.preventDefault();
                  const r = e.currentTarget.getBoundingClientRect();
                  const t = TYPE_OF[type];
                  addObject(type, (e.clientX - r.left) / scale - t.w / 2, (e.clientY - r.top) / scale - t.h / 2);
                }}>
                {objs.map((o, k) => (
                  <div key={o._id} className={`scr-obj ${k === sel ? "sel" : ""} ${!preview && objProblems(k).length ? "bad" : ""}`}
                    style={{ left: o.x, top: o.y, width: o.w, height: o.h }} onPointerDown={(e) => down(e, k, "move")}
                    title={preview ? undefined : objProblems(k).map((x) => x.text).join("; ") || TYPE_OF[o.type]?.name}>
                    <ScreenObject o={o} tags={tagsById} pic={picUrls[o.picture]} hist={hist} plcRunning={plcRunning} />
                    {!preview && k === sel && <div className="scr-handle" onPointerDown={(e) => down(e, k, "resize")} />}
                  </div>
                ))}
                {preview && (
                  <div className="scr-pagebar" style={{ top: CANVAS_H, height: PAGE_BAR }}>
                    <button type="button" onClick={() => showPage((cur - 1 + pages.length) % pages.length)}>‹</button>
                    <span>{page.name}, page {cur + 1} of {pages.length}</span>
                    <button type="button" className="ms-auto" title="The display opens the list of pages here" disabled><i className="bi bi-list-ul" /></button>
                    <button type="button" onClick={() => showPage((cur + 1) % pages.length)}>›</button>
                  </div>
                )}
              </div>
            </div>
            <div className="small text-secondary mt-2">
              {preview
                ? `As the display draws it, with the values now. Buttons and inputs are grey while the PLC is not running${plcRunning ? "" : " (it is not running now)"}.`
                : "716 x 400 display pixels. Drag to move, the corner to resize; arrow keys move by 1, with Shift by 10."}
              {!tags && " Live values: waiting for the device."}
            </div>
            {!preview && pageProblems.length > 0 && (
              <div className="small text-danger mt-1">
                {pageProblems.length} problem{pageProblems.length === 1 ? "" : "s"} on this page:{" "}
                {pageProblems.slice(0, 3).map((x, i) => (
                  <button key={i} type="button" className="btn btn-link btn-sm p-0 text-danger align-baseline me-2" onClick={() => setSel(x.index)}>
                    {x.index >= 0 ? `${TYPE_OF[objs[x.index]?.type]?.name || "object"}: ` : ""}{x.text}
                  </button>
                ))}
                {pageProblems.length > 3 && "…"}
              </div>
            )}
          </div>

          {/* settings */}
          <div className="mdcu-card scr-side">
            {selObj && !preview ? (
              <ObjectSettings key={selObj._id} o={selObj} problems={objectProblems(selObj, tags ? tagsById : {}, picNames)} tags={tags} tagsById={tagsById}
                pictures={pics.pictures} onChange={(patch) => patchObj(sel, patch)} onDelete={() => removeObj(sel)}
                onFront={() => moveObjTo(sel, true)} onBack={() => moveObjTo(sel, false)} onUpload={upload} />
            ) : (
              <>
                <div className="mdcu-stat-label mb-2">Pictures on the device</div>
                {pics.pictures.length === 0 && <div className="small text-secondary mb-2">None yet. A Picture object takes a PNG or JPG.</div>}
                {pics.pictures.map((p) => (
                  <div key={p.name} className="d-flex align-items-center small mb-1">
                    <span className="font-monospace flex-grow-1 text-truncate">{p.name}</span>
                    <span className="text-secondary me-2">{p.width} x {p.height}</span>
                    <button type="button" className="btn btn-link btn-sm text-danger p-0" title="Delete from the device" onClick={() => removePicture(p.name)}><i className="bi bi-trash" /></button>
                  </div>
                ))}
                <div className="small text-secondary mb-3">{(pics.usedBytes / 1048576).toFixed(1)} of {(pics.maxTotal / 1048576).toFixed(0)} MB used</div>
                <div className="small text-secondary">
                  {preview ? "Back to Edit to change the page." : "Select an object on the canvas to change it."}
                </div>
              </>
            )}
          </div>
        </div>
      )}

      {ask && (
        <Dialog title={ask.title} onClose={() => setAsk(null)} buttons={[{ label: ask.label, kind: ask.kind, onClick: () => { const r = ask.run; setAsk(null); r(); } }]}>
          {ask.text}
        </Dialog>
      )}
    </div>
  );
}
