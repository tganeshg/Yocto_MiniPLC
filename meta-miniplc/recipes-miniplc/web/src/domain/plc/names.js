/*
 * domain/plc/names.js --- names the user can write in logic, and where their live
 * values are (cells of the running program, from the compiler's report).
 */
import { timeText } from "./project.js";
import { FB_TYPES } from "./project.js";

const MEMBERS = {
  TON: ["Q", "ET", "IN", "PT"], TOF: ["Q", "ET", "IN", "PT"], TP: ["Q", "ET", "IN", "PT"], TONR: ["Q", "ET", "IN", "R", "PT"],
  CTU: ["Q", "CV", "CU", "R", "PV"], CTD: ["Q", "CV", "CD", "LD", "PV"], CTUD: ["QU", "QD", "CV", "CU", "CD", "R", "LD", "PV"],
  R_TRIG: ["Q", "CLK"], F_TRIG: ["Q", "CLK"], SR: ["Q1", "S1", "R"], RS: ["Q1", "S", "R1"],
};

/**
 * Suggestions for an operand: [{ name, detail, group, write }].
 * In a block only its own variables, tags and I/O are visible.
 */
export function suggestions(project, unit, tags, isBlock) {
  const out = [];
  const add = (name, detail, group, write) => out.push({ name, detail, group, write });
  const vars = (list, group, prefix = "") => {
    for (const v of list || []) {
      if (!v.name) continue;
      const block = project.blocks.find((b) => b.name.toLowerCase() === String(v.type).toLowerCase());
      if (FB_TYPES.includes(v.type)) MEMBERS[v.type].forEach((m) => add(`${prefix}${v.name}.${m}`, v.type, group, false));
      else if (block) block.vars.filter((x) => x.kind === "output").forEach((x) => add(`${prefix}${v.name}.${x.name}`, x.type, group, false));
      else add(`${prefix}${v.name}${/[\[]/.test(v.type) ? "[0]" : ""}`, v.type, group, v.kind !== "const" && v.kind !== "input");
    }
  };
  vars(unit?.vars, "Variables");
  if (!isBlock) vars(project.globals, "PLC tags", "plc.");
  for (let i = 1; i <= 4; i++) add(`io.di${i}`, "BOOL", "Digital inputs", false);
  for (let i = 1; i <= 4; i++) add(`io.do${i}`, "BOOL", "Digital outputs", true);
  for (const t of tags || []) {
    if (t.source === "io" || t.source === "plc" || t.type === "string" || t.count > 1) continue;
    const scaled = t.type !== "bool" && (t.scale !== 1 || t.offset !== 0);
    add(t.id, `${scaled ? "LREAL" : t.type.toUpperCase()}${t.unit ? ` ${t.unit}` : ""}`, "Device tags", false);
    add(`${t.id}.OK`, "quality", "Device tags", false);
  }
  return out;
}

const FLOAT = new Set(["REAL", "LREAL"]);
export const isFloat = (type) => FLOAT.has(type);

/** name (lower case) -> { cell, type } for one unit of a compiled project. */
export function valueMap(report, unitName) {
  const m = new Map();
  if (!report) return m;
  const put = (k, cell, type) => { const n = k.toLowerCase(); if (!m.has(n)) m.set(n, { cell, type }); };
  const sym = (s, prefix) => {
    const short = s.name.slice(prefix.length);
    if (s.members) {
      s.members.split(" ").forEach((x, i) => { const [n, t] = x.split(":"); put(`${short}.${n}`, s.cell + i, t); });
      put(short, s.cell, s.type);
    } else if (s.count) for (let i = 0; i < s.count && i < 200; i++) put(`${short}[${(s.lo || 0) + i}]`, s.cell + i, s.type);
    else put(short, s.cell, s.type);
  };
  for (const s of report.symbols || []) if (s.name.startsWith(`${unitName}.`)) sym(s, `${unitName}.`);
  for (const s of report.symbols || []) if (s.name.startsWith("plc.")) { sym(s, "plc."); sym(s, ""); }
  for (const b of report.binds || []) {
    if (b.kind === "di") put(`io.di${b.addr + 1}`, b.cell, "BOOL");
    else if (b.kind === "do") put(`io.do${b.addr + 1}`, b.cell, "BOOL");
    else if (b.kind === "tag") { put(b.id, b.cell, b.type); if (b.okCell != null) put(`${b.id}.ok`, b.okCell, "BOOL"); }
    else if (b.kind === "regIn" || b.kind === "regOut") { put(`%r${b.addr}:${b.type}`, b.cell, b.type); if (b.type === "UINT") put(`%r${b.addr}`, b.cell, b.type); }
  }
  return m;
}

/** Display text of a live value. */
export function liveText(v, type) {
  if (v == null) return "—";
  if (type === "BOOL") return v ? "ON" : "OFF";
  if (type === "TIME") return timeText(v);
  if (isFloat(type)) return Math.abs(v) >= 1e7 || (v !== 0 && Math.abs(v) < 1e-4) ? Number(v).toExponential(3) : String(Math.round(v * 10000) / 10000);
  return String(v);
}
