import { useCallback, useEffect, useRef, useState } from "react";
import { checkProject, errorText, getProject, saveProject } from "../api/plc.js";
import { normalise } from "../domain/plc/project.js";

/*
 * usePlcProject --- the draft project: load, undo, autosave, background check.
 * Two people can open the page: a save over somebody else's change is refused by the
 * device and reported as a conflict, never silently overwritten.
 */
const KEEP = 100;

export function usePlcProject() {
  const [project, setProject] = useState(null);
  const [saved, setSaved] = useState("loading");        // loading | saved | dirty | saving | conflict | error
  const [error, setError] = useState(null);
  const [report, setReport] = useState(null);
  const [checking, setChecking] = useState(false);
  const rev = useRef(0);
  const past = useRef([]), future = useRef([]);
  const last = useRef({ key: "", t: 0 });
  const cur = useRef(null);
  const clean = useRef(null);                           // the project as it is on the device
  const saving = useRef(null);

  const load = useCallback(async () => {
    try {
      const d = await getProject();
      rev.current = d.rev;
      const p = normalise(d.project);
      cur.current = clean.current = p;
      past.current = [];
      future.current = [];
      setProject(p);
      setSaved("saved");
      setError(null);
    } catch (e) {
      setSaved("error");
      setError(errorText(e));
    }
  }, []);
  useEffect(() => { load(); }, [load]);

  const put = (p) => { cur.current = p; setProject(p); setSaved((s) => (s === "conflict" ? s : "dirty")); };
  /** key: changes with the same key in quick succession are one undo step (typing). */
  const change = useCallback((p, key = "") => {
    const now = Date.now();
    if (!(key && key === last.current.key && now - last.current.t < 1000)) {
      past.current.push(cur.current);
      if (past.current.length > KEEP) past.current.shift();
    }
    last.current = { key, t: now };
    future.current = [];
    put(p);
  }, []);
  const undo = useCallback(() => { if (past.current.length) { future.current.push(cur.current); last.current.key = ""; put(past.current.pop()); } }, []);
  const redo = useCallback(() => { if (future.current.length) { past.current.push(cur.current); last.current.key = ""; put(future.current.pop()); } }, []);

  /** Save now. Returns true when the device has the current project. */
  const save = useCallback(async (overwrite) => {
    while (saving.current) await saving.current;
    if (clean.current === cur.current && !overwrite) return true;
    const p = cur.current;
    setSaved("saving");
    saving.current = (async () => {
      try {
        if (overwrite) rev.current = (await getProject()).rev;
        rev.current = (await saveProject(rev.current, p)).rev;
        clean.current = p;
        setError(null);
        setSaved(cur.current === p ? "saved" : "dirty");
        return true;
      } catch (e) {
        setError(errorText(e));
        setSaved(e?.status === 409 ? "conflict" : "error");
        return false;
      }
    })();
    const ok = await saving.current;
    saving.current = null;
    return ok;
  }, []);

  useEffect(() => {
    if (!project || saved !== "dirty") return undefined;
    const id = setTimeout(() => save(), 1200);
    return () => clearTimeout(id);
  }, [project, saved, save]);

  /* retry after the device was away */
  useEffect(() => {
    if (saved !== "error" || !project || clean.current === cur.current) return undefined;
    const id = setTimeout(() => save(), 5000);
    return () => clearTimeout(id);
  }, [saved, project, save]);

  useEffect(() => {
    const warn = (ev) => { if (clean.current !== cur.current) { ev.preventDefault(); ev.returnValue = ""; } };
    window.addEventListener("beforeunload", warn);
    return () => { window.removeEventListener("beforeunload", warn); if (cur.current && clean.current !== cur.current) save(); };
  }, [save]);

  /* check shortly after the last change; the device does one at a time */
  const seq = useRef(0);
  useEffect(() => {
    if (!project) return undefined;
    const my = ++seq.current;
    const id = setTimeout(async () => {
      setChecking(true);
      try {
        const r = await checkProject(project);
        if (my === seq.current) setReport(r);
      } catch { /* shown by the save state */ }
      if (my === seq.current) setChecking(false);
    }, 600);
    return () => clearTimeout(id);
  }, [project]);

  return {
    project, change, undo, redo, canUndo: past.current.length > 0, canRedo: future.current.length > 0,
    saved, error, save, reload: load, report, checking, getRev: () => rev.current,
  };
}
