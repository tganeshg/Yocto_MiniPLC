/*
 * domain/plc/project.js --- the project document and how to change it. No React, no HTTP.
 *
 * Every function that changes something returns a new project; the old one stays
 * valid, which is what undo relies on.
 *
 * Ladder: rung.logic is a series { t: "ser", items } of elements and parallels
 * { t: "par", branches: [series] }. A position is a path:
 * a list of keys from rung.logic, for example ["items", 2, "branches", 0, "items", 1].
 */

export const TYPES = ["BOOL", "INT", "UINT", "DINT", "UDINT", "LINT", "REAL", "LREAL", "TIME"];
export const FB_TYPES = ["TON", "TOF", "TP", "TONR", "CTU", "CTD", "CTUD", "R_TRIG", "F_TRIG", "SR", "RS"];

export const emptyProject = () => ({
  cycleMs: 10, globals: [], programs: [], blocks: [], tests: [], inputs: {}, outputs: { hold: [false, false, false, false] },
});

/** Fill in what an older or hand-made document may lack. */
export function normalise(p) {
  const e = emptyProject();
  const o = p && typeof p === "object" ? p : {};
  const arr = (x) => (Array.isArray(x) ? x : []);
  return {
    ...e, ...o,
    globals: arr(o.globals), programs: arr(o.programs), blocks: arr(o.blocks), tests: arr(o.tests),
    inputs: o.inputs && typeof o.inputs === "object" ? o.inputs : {},
    outputs: { hold: [0, 1, 2, 3].map((i) => !!o.outputs?.hold?.[i]) },
  };
}

export const clone = (x) => (x === undefined ? undefined : JSON.parse(JSON.stringify(x)));

let idCounter = 0;
export const newId = () => `e${Date.now().toString(36)}${(idCounter++).toString(36)}`;

/** Copies get ids of their own: ids are unique in a project. */
export function freshIds(node) {
  const n = clone(node);
  const walk = (x) => {
    if (x.id) x.id = newId();
    (x.items || []).forEach(walk);
    (x.branches || []).forEach(walk);
  };
  walk(n);
  return n;
}

export const series = (items = []) => ({ t: "ser", items });
export const newRung = () => ({ id: newId(), comment: "", logic: series() });

/** Name that is not used yet: Main, Main2, ... with the language's ending. */
export function freeName(used, base, suffix = "") {
  const have = new Set(used.map((s) => s.toLowerCase()));
  for (let k = 1; ; k++) {
    const n = `${base}${k > 1 ? k : ""}${suffix}`;
    if (!have.has(n.toLowerCase())) return n;
  }
}

export function newProgram(project, lang) {
  const name = freeName(project.programs.map((p) => p.name), "Program", `_${lang}`);
  const base = { name, lang, every: 1, enabled: true, vars: [] };
  return lang === "LD" ? { ...base, rungs: [newRung()] } : { ...base, source: "" };
}
export function newBlock(project, lang) {
  const name = freeName(project.blocks.map((p) => p.name), "Block");
  const base = { name, lang, vars: [] };
  return lang === "LD" ? { ...base, rungs: [newRung()] } : { ...base, source: "" };
}

/** Change one unit (program or block). */
export function updateUnit(project, ref, fn) {
  const list = project[ref.list].map((u, i) => (i === ref.index ? fn(u) : u));
  return { ...project, [ref.list]: list };
}
export const unitOf = (project, ref) => (ref ? project[ref.list]?.[ref.index] : undefined);

/** Name of a program with the right ending, whatever the user typed. */
export function programName(text, lang) {
  const base = text.trim().replace(/[^A-Za-z0-9_]/g, "_").replace(/_(LD|ST)$/i, "");
  return `${base || "Program"}_${lang}`.slice(0, 31);
}

/* ---- ladder ---------------------------------------------------------- */

const at = (node, path) => path.reduce((n, k) => (n == null ? n : n[k]), node);

/** Copy of root with the node at path replaced by fn(node). */
export function mapAt(root, path, fn) {
  if (path.length === 0) return fn(root);
  const [k, ...rest] = path;
  const copy = Array.isArray(root) ? root.slice() : { ...root };
  copy[k] = mapAt(root[k], rest, fn);
  return copy;
}

export const nodeAt = (rung, path) => at(rung?.logic, path);

/** Insert node before index i of the series at path. */
export const insertInto = (rung, path, i, node) => ({
  ...rung, logic: mapAt(rung.logic, path, (s) => ({ ...s, items: [...s.items.slice(0, i), node, ...s.items.slice(i)] })),
});

export const replaceAt = (rung, path, fn) => ({ ...rung, logic: mapAt(rung.logic, path, fn) });

/** Remove what is left over after a deletion: empty branches, parallels of one branch. */
export function tidy(node) {
  if (node.t === "ser") {
    const items = [];
    for (const x of node.items) {
      const y = tidy(x);
      if (y.t === "par" && y.branches.length === 0) continue;
      if (y.t === "par" && y.branches.length === 1) items.push(...y.branches[0].items);
      else items.push(y);
    }
    return { ...node, items };
  }
  if (node.t === "par") return { ...node, branches: node.branches.map(tidy).filter((b) => b.items.length > 0) };
  return node;
}

export function removeAt(rung, path) {
  const parent = path.slice(0, -1), k = path[path.length - 1];
  const logic = mapAt(rung.logic, parent, (list) => list.filter((_, i) => i !== k));
  return { ...rung, logic: tidy(logic) };
}

/** Put the element at path into a new parallel with an empty second branch. */
export const addBranch = (rung, path) =>
  replaceAt(rung, path, (n) => ({ t: "par", branches: [series([n]), series()] }));

/** Path of the parallel that contains path, or null. */
export function parentPar(path) {
  for (let i = path.length - 1; i >= 0; i--) if (path[i] === "branches") return path.slice(0, i);
  return null;
}
export const addLevel = (rung, parPath) =>
  replaceAt(rung, parPath, (n) => ({ ...n, branches: [...n.branches, series()] }));

/** Where a new element goes: after the selected one, else at the end of the rung. */
export function insertPoint(rung, path) {
  if (path && path.length && path[path.length - 2] === "items") return { path: path.slice(0, -2), index: path[path.length - 1] + 1 };
  if (path && path.length && path[path.length - 2] === "branches") return { path, index: nodeAt(rung, path)?.items.length ?? 0 };
  return { path: [], index: rung.logic.items.length };
}

/** Move an element to a drop place; both in the same rung list. */
export function moveNode(rungs, from, to) {
  const node = nodeAt(rungs[from.rung], from.path);
  if (!node) return rungs;
  /* not into itself */
  if (from.rung === to.rung && to.path.length >= from.path.length && from.path.every((k, i) => to.path[i] === k)) return rungs;
  /* insert first, so that the target path is still right; mark, then remove the old one */
  const marked = rungs.map((r, i) => (i === from.rung ? replaceAt(r, from.path, (n) => ({ ...n, moved: true })) : r));
  const placed = marked.map((r, i) => (i === to.rung ? insertInto(r, to.path, to.index, clone(node)) : r));
  const strip = (n) => {
    if (n.t === "ser") return { ...n, items: n.items.filter((x) => !x.moved).map(strip) };
    if (n.t === "par") return { ...n, branches: n.branches.map(strip) };
    return n;
  };
  return placed.map((r, i) => (i === from.rung ? { ...r, logic: tidy(strip(r.logic)) } : r));
}

/** All elements of a rung, depth first. */
export function elements(node, out = []) {
  if (!node) return out;
  if (node.t === "ser") node.items.forEach((x) => elements(x, out));
  else if (node.t === "par") node.branches.forEach((x) => elements(x, out));
  else out.push(node);
  return out;
}

/** Path of the element with this id in a list of rungs: { rung, path } or null. */
export function findElement(rungs, id) {
  const walk = (n, path) => {
    if (n.id === id && n.t !== "ser" && n.t !== "par") return path;
    const list = n.t === "ser" ? "items" : n.t === "par" ? "branches" : null;
    for (let i = 0; list && i < n[list].length; i++) {
      const p = walk(n[list][i], [...path, list, i]);
      if (p) return p;
    }
    return null;
  };
  for (let r = 0; r < (rungs || []).length; r++) {
    const p = walk(rungs[r].logic, []);
    if (p) return { rung: r, path: p };
  }
  return null;
}

/* ---- file ------------------------------------------------------------- */

export function exportText(project) {
  return JSON.stringify({ format: "flexidon-plc", version: 1, project }, null, 2);
}
export function importText(text) {
  const o = JSON.parse(text);
  if (o?.format !== "flexidon-plc" || !o.project) throw new Error("This is not a PLC project file.");
  return normalise(o.project);
}

/* ---- times ------------------------------------------------------------- */

export function timeText(ms) {
  if (ms == null) return "—";
  if (ms === 0) return "T#0s";
  let x = Math.abs(Math.round(ms)), s = ms < 0 ? "T#-" : "T#";
  for (const [u, k] of [["d", 86400000], ["h", 3600000], ["m", 60000], ["s", 1000], ["ms", 1]]) {
    const n = Math.floor(x / k);
    if (n) s += n + u;
    x -= n * k;
  }
  return s;
}
