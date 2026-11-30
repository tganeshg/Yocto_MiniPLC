import { lazy, Suspense, useCallback, useEffect, useMemo, useRef, useState } from "react";
import { applyProject, command, errorText, getApplied, getStatus, getVersions, rollback, sim, testProject } from "../api/plc.js";
import { getTags, getTagValues } from "../api/tags.js";
import { EXAMPLES } from "../domain/plc/examples.js";
import { suggestions } from "../domain/plc/names.js";
import { clone, exportText, freeName, importText, newBlock, newProgram, normalise, programName, unitOf, updateUnit } from "../domain/plc/project.js";
import { usePlcProject } from "../hooks/usePlcProject.js";
import { usePlcLive } from "../hooks/usePlcLive.js";
import { usePoll } from "../hooks/usePoll.js";
import Dialog from "../components/plc/Dialog.jsx";
import IoPanel from "../components/plc/IoPanel.jsx";
import LadderEditor from "../components/plc/LadderEditor.jsx";
import Runtime from "../components/plc/Runtime.jsx";
import Tests from "../components/plc/Tests.jsx";
import Trend from "../components/plc/Trend.jsx";
import Variables from "../components/plc/Variables.jsx";
import "../styles/plc.css";

const StEditor = lazy(() => import("../components/plc/StEditor.jsx"));

/*
 * Plc --- Configuration > PLC: write programs in ladder (_LD) and structured text (_ST),
 * check, simulate and test them, apply them to the device and watch them run.
 *
 *   edit    the draft, saved on the device
 *   sim     the draft, in a simulator on the device; real outputs are not touched
 *   online  the applied program with live values, read only
 */

const TABS = [["logic", "Logic", "bi-diagram-3"], ["vars", "Variables", "bi-list-ul"], ["tests", "Tests", "bi-clipboard-check"], ["trend", "Trend", "bi-graph-up"], ["run", "Runtime", "bi-cpu"]];
const SAVED = { loading: "Loading…", saved: "Saved", dirty: "Saving…", saving: "Saving…", conflict: "Conflict", error: "Not saved" };

export default function Plc() {
  const P = usePlcProject();
  const { project, change, report } = P;
  const [ref, setRef] = useState(null);                 // { list, index }
  const [tab, setTab] = useState("logic");
  const [mode, setMode] = useState("edit");
  const [applied, setApplied] = useState(null);
  const [versions, setVersions] = useState(null);
  const [simRep, setSimRep] = useState(null);
  const [tests, setTests] = useState(null);
  const [testing, setTesting] = useState(false);
  const [busy, setBusy] = useState(false);
  const [dialog, setDialog] = useState(null);
  const [notice, setNotice] = useState(null);           // { kind, text }
  const [goto, setGoto] = useState(null);
  const [filter, setFilter] = useState("all");
  const [trend, setTrend] = useState([]);
  const [liveInputs, setLiveInputs] = useState(false);
  const [tags, setTags] = useState([]);
  const [showIo, setShowIo] = useState(true);
  const fileIn = useRef(null);

  const { data: status, error: statusErr } = usePoll(getStatus, 1000);
  useEffect(() => { getTags().then((r) => setTags(r.tags)).catch(() => {}); }, []);
  const reloadApplied = useCallback(async () => {
    try { setVersions((await getVersions()).versions); } catch { /* status shows it */ }
    try { const a = await getApplied(); setApplied({ ...a, project: normalise(a.project) }); } catch { setApplied(null); }
  }, []);
  useEffect(() => { reloadApplied(); }, [reloadApplied, status?.appliedHash]);

  const say = (kind, text) => setNotice({ kind, text });
  useEffect(() => {
    if (!notice || notice.kind === "danger") return undefined;
    const id = setTimeout(() => setNotice(null), 5000);
    return () => clearTimeout(id);
  }, [notice]);

  /* what is shown: the draft, or the applied program when online */
  const shown = mode === "online" ? applied?.project : project;
  const rep = mode === "online" ? applied?.report : mode === "sim" ? simRep : report;
  const unit = shown ? unitOf(shown, ref) : undefined;
  const isBlock = ref?.list === "blocks";
  useEffect(() => {
    if (shown && !unit && shown.programs.length) setRef({ list: "programs", index: 0 });
  }, [shown, unit]);

  const L = usePlcLive(mode, mode === "edit" ? null : rep, isBlock ? "" : unit?.name || "", simRep?.sid, trend);
  const readOnly = mode !== "edit";
  useEffect(() => {                                     // the program on the device was replaced, or the simulation ended
    if (L.error?.status !== 409) return;
    if (mode === "online") reloadApplied();
    else if (mode === "sim") { setMode("edit"); say("warning", "The simulation has ended."); }
  }, [L.error, mode, reloadApplied]);

  const names = useMemo(() => (shown ? suggestions(shown, unit, tags, isBlock) : []), [shown, unit, tags, isBlock]);
  const diags = useMemo(() => rep?.diags || [], [rep]);
  const mine = useMemo(() => diags.filter((d) => d.prog === unit?.name), [diags, unit?.name]);
  const errors = diags.filter((d) => d.sev === "error").length, warnings = diags.length - errors;
  const testNames = useMemo(() => {
    const out = [];
    for (const b of report?.binds || []) {
      if (b.kind === "di") out.push(`io.di${b.addr + 1}`);
      else if (b.kind === "do") out.push(`io.do${b.addr + 1}`);
      else if (b.kind === "tag") out.push(b.id, `${b.id}.OK`);
      else if (b.kind === "plc") out.push(b.id);
      else out.push(`%R${b.addr}:${b.type}`);
    }
    for (const s of report?.symbols || []) {
      if (s.members) s.members.split(" ").forEach((m) => out.push(`${s.name}.${m.split(":")[0]}`));
      else if (!s.name.startsWith("plc.")) out.push(s.name);
    }
    return [...new Set(out)].sort();
  }, [report]);

  if (!project) {
    return <div className="mdcu-card">{P.saved === "error" ? <div className="alert alert-danger mb-0">The device does not answer. {P.error} <button className="btn btn-link btn-sm p-0" onClick={P.reload}>Try again</button></div> : "Loading…"}</div>;
  }

  /* ---- editing ---- */
  const setUnit = (u, key) => change(updateUnit(project, ref, () => u), key || `${ref.list}${ref.index}`);
  const addUnit = (list, lang) => {
    const u = list === "programs" ? newProgram(project, lang) : newBlock(project, lang);
    change({ ...project, [list]: [...project[list], u] });
    setRef({ list, index: project[list].length });
    setTab("logic");
  };
  const removeUnit = (list, index) => setDialog({
    title: `Delete ${project[list][index].name}?`, body: "Undo brings it back until you leave the page.",
    buttons: [{ label: "Delete", kind: "danger", onClick: () => { change({ ...project, [list]: project[list].filter((_, i) => i !== index) }); setRef(null); setDialog(null); } }],
  });
  const moveUnit = (index, d) => {
    const n = project.programs.slice(), to = index + d;
    if (to < 0 || to >= n.length) return;
    [n[index], n[to]] = [n[to], n[index]];
    change({ ...project, programs: n });
    if (ref?.list === "programs") setRef({ list: "programs", index: ref.index === index ? to : ref.index === to ? index : ref.index });
  };
  const rename = (list, index, text) => {
    const u = project[list][index];
    const base = list === "programs" ? programName(text, u.lang) : text.trim().replace(/[^A-Za-z0-9_]/g, "_").slice(0, 31);
    if (!base || base === u.name) return;
    const others = project[list].filter((_, i) => i !== index).map((x) => x.name);
    const name = list === "programs" ? freeName(others, base.slice(0, -3), `_${u.lang}`) : freeName(others, base);
    let p = updateUnit(project, { list, index }, (x) => ({ ...x, name }));
    if (list === "blocks") {                            // variables and ladder boxes of this type
      const old = u.name.toLowerCase();
      const types = (vs) => vs.map((v) => (String(v.type).toLowerCase() === old ? { ...v, type: name } : v));
      const walk = (n) => ({ ...n, ...(n.items ? { items: n.items.map(walk) } : {}), ...(n.branches ? { branches: n.branches.map(walk) } : {}), ...(n.t === "box" && String(n.fn).toLowerCase() === old ? { fn: name } : {}) });
      const fix = (x) => ({ ...x, vars: types(x.vars || []), ...(x.rungs ? { rungs: x.rungs.map((r) => ({ ...r, logic: walk(r.logic) })) } : {}) });
      p = { ...p, globals: types(p.globals), programs: p.programs.map(fix), blocks: p.blocks.map(fix) };
    } else {                                            // test names
      const re = new RegExp(`^${u.name}\\.`, "i");
      const keys = (o) => Object.fromEntries(Object.entries(o || {}).map(([k, v]) => [k.replace(re, `${name}.`), v]));
      p = { ...p, tests: p.tests.map((t) => ({ ...t, steps: (t.steps || []).map((s) => ({ ...s, set: keys(s.set), expect: keys(s.expect) })) })) };
    }
    change(p);
  };
  const addExample = (ex) => {
    const x = clone(ex.make());
    const lang = x.program.lang, old = x.program.name;
    x.program.name = freeName(project.programs.map((p) => p.name), old.slice(0, -3), `_${lang}`);
    const have = new Set(project.globals.map((g) => g.name.toLowerCase()));
    change({
      ...project,
      programs: [...project.programs, x.program],
      globals: [...project.globals, ...(x.globals || []).filter((g) => !have.has(g.name.toLowerCase()))],
      tests: [...project.tests, ...(x.tests || []).map((t) => ({ ...t, name: freeName(project.tests.map((q) => q.name), t.name) }))],
    });
    setRef({ list: "programs", index: project.programs.length });
    setTab("logic");
    setDialog(null);
  };
  const declare = (name, type) => setUnit({ ...unit, vars: [...(unit.vars || []), { name, type, kind: "local", init: "", comment: "" }] }, "");
  const exportFile = () => {
    const a = document.createElement("a");
    a.href = URL.createObjectURL(new Blob([exportText(project)], { type: "application/json" }));
    a.download = "plc-project.json";
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 1000);
  };
  const importFile = async (ev) => {
    const f = ev.target.files?.[0];
    ev.target.value = "";
    if (!f) return;
    try { const p = importText(await f.text()); change(p); setRef(null); say("success", "Project loaded. Undo brings the old one back."); } catch (e) { say("danger", e.message); }
  };

  /* ---- simulate, online ---- */
  const startSim = async () => {
    setBusy(true);
    try {
      const r = await sim({ start: true, project });
      if (!r.ok) { say("danger", "Correct the errors first."); setFilter("error"); } else {
        setSimRep(r);
        setMode("sim");
        if (tab !== "trend" && tab !== "vars") setTab("logic");
        await sim({ sid: r.sid, cmd: "run" });
      }
    } catch (e) { say("danger", errorText(e)); }
    setBusy(false);
  };
  const simCmd = async (body) => { try { await L.ask(body); } catch (e) { say("danger", errorText(e)); } };
  const stopSim = async () => { setMode("edit"); try { await sim({ sid: simRep.sid, stop: true }); } catch { /* already gone */ } };
  const goOnline = async () => {
    if (mode === "sim") await stopSim();
    await reloadApplied();
    setMode("online");
  };

  /* ---- test, apply, run ---- */
  const runTests = async () => {
    setTesting(true);
    try {
      const r = await testProject(project);
      setTests(r.tests);
      if (!r.ok) say("danger", "Correct the errors first.");
      else say(r.testsOk ? "success" : "danger", r.testsOk ? `All ${r.tests.length} tests passed.` : `${r.tests.filter((t) => !t.ok).length} of ${r.tests.length} tests failed.`);
    } catch (e) { say("danger", errorText(e)); }
    setTesting(false);
  };
  const doApply = async (force, comment) => {
    setBusy(true);
    try {
      if (!(await P.save())) { say("danger", "The project could not be saved first."); setBusy(false); return; }
      const r = await applyProject(P.getRev(), force, comment);
      setTests(r.tests || []);
      if (r.applied) {
        await reloadApplied();
        setDialog(null);
        say("success", `Version ${r.version} is on the device.`);
      } else if (r.testsFailed) {
        const bad = r.tests.filter((t) => !t.ok);
        setDialog({ title: `${bad.length} of ${r.tests.length} tests failed`, apply: true, comment,
          body: <ul className="mb-0 small">{bad.map((t) => <li key={t.name}><b>{t.name}</b>, step {t.step}: {t.msg}</li>)}</ul>, force: true });
      } else {
        setDialog(null);
        say("danger", "The project has errors and was not applied.");
        setFilter("error");
      }
    } catch (e) { setDialog(null); say("danger", errorText(e)); }
    setBusy(false);
  };
  const cmd = async (c) => {
    setBusy(true);
    try { await command(c); setDialog(null); } catch (e) { setDialog(null); say("danger", errorText(e)); }
    setBusy(false);
  };
  const askRun = () => setDialog({ title: "Start the PLC?", body: "The program will drive the real outputs, starting from its start values.", buttons: [{ label: "Run", kind: "success", onClick: () => cmd("run") }] });
  const askStop = () => setDialog({ title: "Stop the PLC?", body: "The outputs go to their safe state.", buttons: [{ label: "Stop", kind: "danger", onClick: () => cmd("stop") }] });
  const askRollback = (v) => setDialog({ title: `Go back to version ${v.version}?`, body: "It replaces the program on the device now. The project in the editor stays as it is.",
    buttons: [{ label: "Go back", onClick: async () => { setBusy(true); try { await rollback(v.version); await reloadApplied(); setDialog(null); say("success", `Version ${v.version} is on the device.`); } catch (e) { setDialog(null); say("danger", errorText(e)); } setBusy(false); } }] });
  const openApplied = () => setDialog({ title: "Open the applied program in the editor?", body: "It replaces the project in the editor. Undo brings it back.",
    buttons: [{ label: "Open", onClick: () => { change(clone(applied.project)); setRef(null); setMode("edit"); setTab("logic"); setDialog(null); } }] });

  const jump = (d) => {
    const list = shown.programs.findIndex((p) => p.name === d.prog) >= 0 ? "programs" : shown.blocks.findIndex((p) => p.name === d.prog) >= 0 ? "blocks" : null;
    if (!list) { setTab("vars"); return; }
    setRef({ list, index: shown[list].findIndex((p) => p.name === d.prog) });
    setTab(d.line ? "logic" : "vars");
    setTimeout(() => setGoto({ ...d }), 50);
  };
  const onKey = (ev) => {
    if (!(ev.ctrlKey || ev.metaKey) || readOnly) return;
    const inText = ev.target.closest?.(".cm-editor") || /^(INPUT|TEXTAREA)$/.test(ev.target.tagName);
    if (inText) return;
    if (ev.key === "z" && !ev.shiftKey) { ev.preventDefault(); P.undo(); }
    else if (ev.key === "y" || (ev.key.toLowerCase() === "z" && ev.shiftKey)) { ev.preventDefault(); P.redo(); }
  };

  const st = status?.runtime ? status.state : null;
  const differs = applied && mode === "edit" && report?.hash && report.hash !== status?.appliedHash;
  const simInfo = mode === "sim" ? L.info : null;
  const shownDiags = diags.filter((d) => filter === "all" || d.sev === filter);

  return (
    <div className="plc" onKeyDown={onKey}>
      {/* ---- toolbar ---- */}
      <div className="plc-bar">
        <div className="btn-group btn-group-sm">
          <button type="button" className="btn btn-outline-secondary" title="Undo (Ctrl+Z)" aria-label="Undo" disabled={readOnly || !P.canUndo} onClick={P.undo}><i className="bi bi-arrow-counterclockwise" /></button>
          <button type="button" className="btn btn-outline-secondary" title="Redo (Ctrl+Y)" aria-label="Redo" disabled={readOnly || !P.canRedo} onClick={P.redo}><i className="bi bi-arrow-clockwise" /></button>
        </div>
        <span className={`plc-saved is-${P.saved}`} title={P.error || ""}>{SAVED[P.saved]}</span>
        <button type="button" className={`plc-check ${errors ? "is-bad" : warnings ? "is-warn" : "is-ok"}`} onClick={() => setFilter(errors ? "error" : "all")}
          title={rep?.stats ? `${rep.stats.instructions} of ${rep.stats.maxInstructions} instructions, about ${rep.stats.estimateUs} µs per scan` : ""}>
          {P.checking ? <span className="spinner-border spinner-border-sm" /> : <i className={`bi ${errors ? "bi-x-circle" : warnings ? "bi-exclamation-triangle" : "bi-check-circle"}`} />}
          {errors ? `${errors} error${errors > 1 ? "s" : ""}` : warnings ? `${warnings} warning${warnings > 1 ? "s" : ""}` : report ? "No errors" : "Checking"}
        </button>
        <span className="plc-sep" />
        {mode === "sim" ? (
          <>
            <span className="badge text-bg-info">Simulation</span>
            <div className="btn-group btn-group-sm">
              {simInfo?.running ? <button type="button" className="btn btn-outline-secondary" title="Pause" aria-label="Pause" onClick={() => simCmd({ cmd: "pause" })}><i className="bi bi-pause-fill" /></button>
                : <button type="button" className="btn btn-outline-success" title="Run" aria-label="Run simulation" onClick={() => simCmd({ cmd: "run" })}><i className="bi bi-play-fill" /></button>}
              <button type="button" className="btn btn-outline-secondary" title="One scan" aria-label="One scan" onClick={() => simCmd({ cmd: "step", scans: 1 })}><i className="bi bi-skip-end-fill" /></button>
              <button type="button" className="btn btn-outline-secondary" title="Start again" aria-label="Restart simulation" onClick={() => simCmd({ cmd: "restart" })}><i className="bi bi-skip-start-fill" /></button>
              <button type="button" className="btn btn-outline-danger" title="End the simulation" aria-label="End simulation" onClick={stopSim}><i className="bi bi-stop-fill" /></button>
            </div>
            <span className="small text-secondary text-nowrap">{simInfo ? `${simInfo.scans} scans, ${(simInfo.ms / 1000).toFixed(1)} s` : ""}</span>
            {simInfo?.fault && <span className="badge text-bg-danger">{simInfo.fault}{simInfo.faultProg ? ` (${simInfo.faultProg}, line ${simInfo.faultLine})` : ""}</span>}
          </>
        ) : (
          <>
            <button type="button" className="btn btn-outline-primary btn-sm" disabled={busy || mode === "online" || errors > 0 || !project.programs.length} onClick={startSim} title="Try it without touching real outputs"><i className="bi bi-play-circle me-1" />Simulate</button>
            <button type="button" className="btn btn-outline-primary btn-sm" disabled={testing || errors > 0 || !project.tests.length} onClick={runTests} title="Run the saved tests">{testing ? <span className="spinner-border spinner-border-sm me-1" /> : <i className="bi bi-clipboard-check me-1" />}Test</button>
          </>
        )}
        <button type="button" className="btn btn-primary btn-sm" disabled={busy || mode !== "edit" || errors > 0 || !project.programs.length} onClick={() => setDialog({ title: "Apply to the device", apply: true, comment: "" })}>
          <i className="bi bi-upload me-1" />Apply{differs && <span className="plc-dot" title="The editor differs from the device" />}
        </button>
        <span className="plc-sep ms-auto" />
        <div className="btn-group btn-group-sm" role="group" aria-label="View">
          <button type="button" className={`btn btn-outline-secondary${mode === "edit" ? " active" : ""}`} onClick={() => (mode === "sim" ? stopSim() : setMode("edit"))}>Edit</button>
          <button type="button" className={`btn btn-outline-secondary${mode === "online" ? " active" : ""}`} disabled={!status?.appliedHash} onClick={goOnline} title="The program on the device with live values">Online</button>
        </div>
        <span className={`plc-state is-${st || "off"}`}><i className="bi bi-circle-fill" />{st === "run" ? "RUN" : st === "fault" ? "FAULT" : st === "stop" ? "STOP" : "not running"}</span>
        {st === "run" && <button type="button" className="btn btn-outline-danger btn-sm" disabled={busy} onClick={askStop}><i className="bi bi-stop-fill me-1" />Stop</button>}
        {st === "stop" && <button type="button" className="btn btn-success btn-sm" disabled={busy || !status.hash} onClick={askRun}><i className="bi bi-play-fill me-1" />Run</button>}
        {st === "fault" && <button type="button" className="btn btn-danger btn-sm" onClick={() => setTab("run")}>Details</button>}
      </div>

      {P.saved === "conflict" && (
        <div className="alert alert-warning d-flex flex-wrap align-items-center gap-2 py-2">
          <span><i className="bi bi-people me-1" />Somebody else has changed the project since you opened it.</span>
          <button type="button" className="btn btn-warning btn-sm ms-auto" onClick={P.reload}>Load theirs</button>
          <button type="button" className="btn btn-outline-warning btn-sm" onClick={() => P.save(true)}>Keep mine</button>
        </div>
      )}
      {P.saved === "error" && <div className="alert alert-danger py-2 small">The project could not be saved: {P.error}. Trying again…</div>}
      {notice && <div className={`alert alert-${notice.kind} py-2 small d-flex`} role="status">{notice.text}<button type="button" className="btn-close ms-auto" aria-label="Close" onClick={() => setNotice(null)} /></div>}
      {statusErr && <div className="alert alert-danger py-2 small">The device does not answer.</div>}
      {mode === "online" && applied && <div className="plc-band">Online: version {applied.version} as it runs on the device. Read only.{L.error && <span className="text-danger ms-2">{L.error.text}</span>}</div>}

      <div className="plc-main">
        {/* ---- programs ---- */}
        <aside className="plc-side">
          {[["programs", "Programs"], ["blocks", "Own blocks"]].map(([list, title]) => (
            <div key={list} className="mb-3">
              <div className="plc-sidehead">{title}
                {!readOnly && <span className="ms-auto">
                  <button type="button" className="btn btn-link btn-sm p-0 me-2" title={`New ${list === "programs" ? "program" : "block"} in ladder`} onClick={() => addUnit(list, "LD")}>+LD</button>
                  <button type="button" className="btn btn-link btn-sm p-0" title={`New ${list === "programs" ? "program" : "block"} in structured text`} onClick={() => addUnit(list, "ST")}>+ST</button>
                </span>}
              </div>
              {(shown?.[list] || []).map((u, i) => {
                const bad = diags.some((d) => d.prog === u.name && d.sev === "error");
                const act = ref?.list === list && ref.index === i;
                return (
                  <div key={i} className={`plc-unit${act ? " is-active" : ""}${u.enabled === false ? " is-off" : ""}`}>
                    <button type="button" className="plc-unitname" onClick={() => { setRef({ list, index: i }); if (tab === "run" || tab === "tests") setTab("logic"); }}
                      onDoubleClick={() => !readOnly && setDialog({ title: "Rename", rename: { list, index: i }, text: u.name })} title={readOnly ? u.name : "Double-click to rename"}>
                      <i className={`bi ${u.lang === "LD" ? "bi-distribute-horizontal" : "bi-code-slash"}`} />{u.name}{bad && <i className="bi bi-x-circle-fill text-danger ms-1" />}
                    </button>
                    {act && !readOnly && (
                      <span className="plc-unittools">
                        {list === "programs" && <>
                          <button type="button" title="Runs earlier" aria-label="Move up" disabled={i === 0} onClick={() => moveUnit(i, -1)}><i className="bi bi-arrow-up" /></button>
                          <button type="button" title="Runs later" aria-label="Move down" disabled={i === project.programs.length - 1} onClick={() => moveUnit(i, 1)}><i className="bi bi-arrow-down" /></button>
                          <button type="button" title={u.enabled === false ? "Enable" : "Disable"} onClick={() => setUnit({ ...u, enabled: u.enabled === false }, "")}><i className={`bi ${u.enabled === false ? "bi-eye" : "bi-eye-slash"}`} /></button>
                        </>}
                        <button type="button" title="Rename" aria-label="Rename" onClick={() => setDialog({ title: "Rename", rename: { list, index: i }, text: u.name })}><i className="bi bi-pencil" /></button>
                        <button type="button" title="Delete" aria-label="Delete" onClick={() => removeUnit(list, i)}><i className="bi bi-trash" /></button>
                      </span>
                    )}
                  </div>
                );
              })}
              {!(shown?.[list] || []).length && <div className="text-secondary small px-1">None</div>}
            </div>
          ))}
          {unit && ref.list === "programs" && (
            <label className="small text-secondary d-flex align-items-center gap-1 mb-3">Runs every
              <input className="form-control form-control-sm" style={{ width: 58 }} type="number" min={1} max={1000} value={unit.every || 1} readOnly={readOnly} onChange={(ev) => setUnit({ ...unit, every: Math.max(1, Math.round(Number(ev.target.value)) || 1) })} />
              {(unit.every || 1) === 1 ? "cycle" : "cycles"}
            </label>
          )}
          {!readOnly && (
            <div className="plc-sidefoot">
              <button type="button" className="btn btn-link btn-sm p-0" onClick={() => setDialog({ title: "Add an example", examples: true, buttons: [] })}><i className="bi bi-collection me-1" />Examples</button>
              <button type="button" className="btn btn-link btn-sm p-0" onClick={exportFile}><i className="bi bi-download me-1" />Export</button>
              <button type="button" className="btn btn-link btn-sm p-0" onClick={() => fileIn.current.click()}><i className="bi bi-folder2-open me-1" />Import</button>
              <input ref={fileIn} type="file" accept=".json,application/json" hidden onChange={importFile} />
            </div>
          )}
        </aside>

        {/* ---- centre ---- */}
        <section className="plc-centre">
          <div className="plc-tabs" role="tablist">
            {TABS.map(([k, l, ic]) => (
              <button key={k} type="button" role="tab" aria-selected={tab === k} className={tab === k ? "active" : ""} onClick={() => setTab(k)}>
                <i className={`bi ${ic}`} /><span>{l}</span>
                {k === "tests" && tests?.some((t) => !t.ok) && <i className="bi bi-x-circle-fill text-danger" />}
                {k === "run" && st === "fault" && <i className="bi bi-exclamation-octagon-fill text-danger" />}
              </button>
            ))}
            <button type="button" className={`ms-auto plc-iotoggle${showIo ? " active" : ""}`} title="Show or hide values" onClick={() => setShowIo((v) => !v)}><i className="bi bi-layout-sidebar-reverse" /></button>
          </div>
          <div className="plc-body">
            {tab === "logic" && (!unit ? (
              <div className="plc-empty">
                <i className="bi bi-diagram-3" />
                <p>No program yet.</p>
                {!readOnly && <div className="d-flex flex-wrap gap-2 justify-content-center">
                  <button type="button" className="btn btn-primary btn-sm" onClick={() => addUnit("programs", "LD")}>New ladder program</button>
                  <button type="button" className="btn btn-primary btn-sm" onClick={() => addUnit("programs", "ST")}>New structured text</button>
                  <button type="button" className="btn btn-outline-primary btn-sm" onClick={() => setDialog({ title: "Add an example", examples: true, buttons: [] })}>Start from an example</button>
                </div>}
              </div>
            ) : unit.lang === "LD" ? (
              <LadderEditor key={`${mode === "online"}${ref.list}${ref.index}`} unit={unit} onChange={setUnit} readOnly={readOnly} project={shown} names={names} diags={mine}
                probe={isBlock ? null : L.probe} live={isBlock ? null : L.live} goto={goto?.prog === unit.name ? goto : null} declare={declare} />
            ) : (
              <Suspense fallback={<div className="p-3 text-secondary small">Loading the editor…</div>}>
                <StEditor key={`${mode === "online"}${ref.list}${ref.index}`} source={unit.source || ""} onChange={(s) => setUnit({ ...unit, source: s }, `src${ref.list}${ref.index}`)} readOnly={readOnly} diags={mine} names={names}
                  live={isBlock ? null : L.live} goto={goto?.prog === unit.name ? goto : null} />
              </Suspense>
            ))}
            {tab === "vars" && <Variables key={`${ref?.list}${ref?.index}`} unit={unit} isBlock={isBlock} onUnit={setUnit} project={shown || project} onProject={(p) => change(p, "project")} readOnly={readOnly} live={mode === "edit" ? null : L.live} tags={tags} report={rep} />}
            {tab === "tests" && <Tests project={shown || project} onProject={(p) => change(p, "tests")} names={testNames} results={tests} onRun={runTests} busy={testing} readOnly={readOnly} />}
            {tab === "trend" && <Trend live={mode === "edit" ? null : L.live} stamp={mode === "sim" ? L.info?.ms : L.stamp} options={mode === "edit" ? [] : [...L.names.entries()].filter(([, x]) => !/^(TON|TOF|TP|TONR|CT|R_T|F_T|SR|RS)/.test(x.type)).map(([n]) => n).sort()} chosen={trend} onChosen={setTrend} />}
            {tab === "run" && <Runtime status={status} versions={versions} onCommand={cmd} onRollback={askRollback} onOpen={openApplied} busy={busy} />}
          </div>
          <div className="plc-problems">
            <div className="plc-probhead">
              {[["all", "All", diags.length], ["error", "Errors", errors], ["warning", "Warnings", warnings]].map(([k, l, n]) => (
                <button key={k} type="button" className={filter === k ? "active" : ""} onClick={() => setFilter(k)}>{l} <b>{n}</b></button>
              ))}
              {rep?.stats && <span className="ms-auto small text-secondary text-nowrap">{rep.stats.instructions} instructions · about {rep.stats.estimateUs} µs of {rep.stats.cycleMs} ms</span>}
            </div>
            <div className="plc-problist">
              {shownDiags.map((d, i) => (
                <button key={i} type="button" className={`plc-prob is-${d.sev}`} onClick={() => jump(d)}>
                  <i className={`bi ${d.sev === "error" ? "bi-x-circle" : "bi-exclamation-triangle"}`} />
                  <span className="font-monospace">{d.prog || "Project"}{d.line ? `:${d.line}` : ""}</span><span>{d.msg}</span>
                </button>
              ))}
              {!shownDiags.length && <div className="text-secondary small px-2 py-1">{report ? "Nothing found." : "Checking…"}</div>}
            </div>
          </div>
        </section>

        {showIo && (
          <aside className="plc-right">
            <IoPanel report={rep} live={mode === "edit" ? null : L.live} mode={mode} simInputs={L.info?.inputs} unitName={unit?.name} vars={isBlock ? [] : unit?.vars}
              onSet={(s) => simCmd({ cmd: "get", set: s })} liveInputs={liveInputs} onLiveInputs={setLiveInputs} />
            {mode === "edit" && <div className="text-secondary small mt-2">Values appear online or in a simulation.</div>}
          </aside>
        )}
      </div>
      <LiveInputs on={mode === "sim" && liveInputs} report={simRep} set={(s) => simCmd({ cmd: "get", set: s })} />

      {dialog?.apply && (
        <Dialog title={dialog.title} busy={busy} onClose={() => setDialog(null)}
          buttons={[{ label: dialog.force ? "Apply anyway" : "Apply", kind: dialog.force ? "danger" : "primary", onClick: () => doApply(!!dialog.force, dialog.comment) }]}>
          {dialog.body || (
            <>
              <p className="small">{st === "run" ? "The PLC is running. The new program takes over between two scans; variables with the same name and type keep their values."
                : "The PLC is stopped and stays stopped until you press Run."}</p>
              {status?.appliedHash === report?.hash && <p className="small text-secondary">The same program is already on the device.</p>}
              {warnings > 0 && <p className="small text-warning"><i className="bi bi-exclamation-triangle me-1" />{warnings} warning{warnings > 1 ? "s" : ""}, see the list below the editor.</p>}
              <label className="form-label small text-secondary mb-1" htmlFor="plcComment">What has changed? (optional)</label>
              <input id="plcComment" className="form-control form-control-sm" maxLength={120} value={dialog.comment} onChange={(ev) => setDialog({ ...dialog, comment: ev.target.value })} onKeyDown={(ev) => ev.key === "Enter" && doApply(false, dialog.comment)} />
            </>
          )}
        </Dialog>
      )}
      {dialog?.rename && (
        <Dialog title="Rename" onClose={() => setDialog(null)} buttons={[{ label: "Rename", onClick: () => { rename(dialog.rename.list, dialog.rename.index, dialog.text); setDialog(null); } }]}>
          <input className="form-control form-control-sm font-monospace" aria-label="New name" autoFocus maxLength={31} value={dialog.text} onChange={(ev) => setDialog({ ...dialog, text: ev.target.value })}
            onKeyDown={(ev) => { if (ev.key === "Enter") { rename(dialog.rename.list, dialog.rename.index, dialog.text); setDialog(null); } }} />
          {dialog.rename.list === "programs" && <div className="form-text small">The ending _LD or _ST is added automatically.</div>}
        </Dialog>
      )}
      {dialog?.examples && (
        <Dialog title={dialog.title} onClose={() => setDialog(null)} buttons={[]}>
          <div className="list-group">{EXAMPLES.map((x) => (
            <button key={x.title} type="button" className="list-group-item list-group-item-action" onClick={() => addExample(x)}><b>{x.title}</b><div className="small text-secondary">{x.note}</div></button>
          ))}</div>
        </Dialog>
      )}
      {dialog && !dialog.apply && !dialog.rename && !dialog.examples && (
        <Dialog title={dialog.title} busy={busy} onClose={() => setDialog(null)} buttons={dialog.buttons}><p className="small mb-0">{dialog.body}</p></Dialog>
      )}
    </div>
  );
}

/* Copies the device's real inputs into the simulation, once a second. */
function LiveInputs({ on, report, set }) {
  const fn = useRef(set);
  fn.current = set;
  useEffect(() => {
    if (!on || !report) return undefined;
    const tick = async () => {
      try {
        const by = new Map((await getTagValues()).tags.map((t) => [t.id, t]));
        const s = {};
        for (const b of report.binds) {
          if (b.kind === "di") { const t = by.get(`io.di${b.addr + 1}`); if (t?.value != null) s[`io.di${b.addr + 1}`] = !!t.value; }
          if (b.kind === "tag") {
            const t = by.get(b.id);
            if (t?.value != null) s[b.id] = t.value;
            if (b.okCell != null || t?.quality !== "good") s[`${b.id}.OK`] = t?.quality === "good";
          }
        }
        fn.current(s);
      } catch { /* next time */ }
    };
    tick();
    const id = setInterval(tick, 1000);
    return () => clearInterval(id);
  }, [on, report]);
  return null;
}
