/*
 * domain/plc/catalog.js --- ladder elements: what the toolbar offers and which
 * operands each has. Names follow IEC 61131-3.
 */
import { newId } from "./project.js";

const box = (fn, ins, outs, hint, inst) => ({ t: "box", fn, ins, outs, hint, inst });
const N = "value or variable", T = "time, e.g. T#5s", B = "BOOL", V = "variable";

export const BOXES = [
  box("TON", [["PT", T]], [["ET", V]], "On delay: on after the rung has been on for PT", true),
  box("TOF", [["PT", T]], [["ET", V]], "Off delay: stays on for PT after the rung went off", true),
  box("TP", [["PT", T]], [["ET", V]], "Pulse: on for PT when the rung goes on", true),
  box("TONR", [["R", B, true], ["PT", T]], [["ET", V]], "On delay that keeps its time; R resets it", true),
  box("CTU", [["R", B, true], ["PV", N]], [["CV", V]], "Count up; on when CV reaches PV", true),
  box("CTD", [["LD", B, true], ["PV", N]], [["CV", V]], "Count down from PV; on at 0; LD loads PV", true),
  box("CTUD", [["CD", B, true], ["R", B, true], ["LD", B, true], ["PV", N]], [["QD", V], ["CV", V]], "Count up with the rung, down with CD", true),
  box("R_TRIG", [], [], "One scan when the rung goes on", true),
  box("F_TRIG", [], [], "One scan when the rung goes off", true),
  box("SR", [["R", B, true]], [], "Latch, set wins: the rung sets, R resets", true),
  box("RS", [["R1", B, true]], [], "Latch, reset wins: the rung sets, R1 resets", true),

  box("EQ", [["A", N], ["B", N]], [], "Passes when A = B"),
  box("NE", [["A", N], ["B", N]], [], "Passes when A is not B"),
  box("GT", [["A", N], ["B", N]], [], "Passes when A > B"),
  box("GE", [["A", N], ["B", N]], [], "Passes when A ≥ B"),
  box("LT", [["A", N], ["B", N]], [], "Passes when A < B"),
  box("LE", [["A", N], ["B", N]], [], "Passes when A ≤ B"),
  box("INRANGE", [["IN", N], ["LO", N], ["HI", N]], [], "Passes when LO ≤ IN ≤ HI"),

  box("ADD", [["A", N], ["B", N]], [["OUT", V]], "OUT = A + B"),
  box("SUB", [["A", N], ["B", N]], [["OUT", V]], "OUT = A − B"),
  box("MUL", [["A", N], ["B", N]], [["OUT", V]], "OUT = A × B"),
  box("DIV", [["A", N], ["B", N]], [["OUT", V]], "OUT = A ÷ B; 0 when B is 0"),
  box("MOD", [["A", N], ["B", N]], [["OUT", V]], "Rest of A ÷ B"),
  box("ABS", [["IN", N]], [["OUT", V]], "Absolute value"),
  box("NEG", [["IN", N]], [["OUT", V]], "OUT = −IN"),
  box("SQRT", [["IN", N]], [["OUT", V]], "Square root"),
  box("MIN", [["A", N], ["B", N]], [["OUT", V]], "Smaller of two"),
  box("MAX", [["A", N], ["B", N]], [["OUT", V]], "Larger of two"),
  box("LIMIT", [["MN", N], ["IN", N], ["MX", N]], [["OUT", V]], "IN kept between MN and MX"),
  box("SCALE", [["IN", N], ["IN_MIN", N], ["IN_MAX", N], ["OUT_MIN", N], ["OUT_MAX", N]], [["OUT", V]], "Linear scaling, e.g. 4..20 mA to 0..100 %"),

  box("MOVE", [["IN", N]], [["OUT", V]], "Copy a value"),
  box("SEL", [["G", B], ["IN0", N], ["IN1", N]], [["OUT", V]], "OUT = IN1 when G is on, else IN0"),
  box("AND", [["A", N], ["B", N]], [["OUT", V]], "Bit by bit"),
  box("OR", [["A", N], ["B", N]], [["OUT", V]], "Bit by bit"),
  box("XOR", [["A", N], ["B", N]], [["OUT", V]], "Bit by bit"),
  box("NOT", [["IN", N]], [["OUT", V]], "Bit by bit"),
  box("SHL", [["IN", N], ["N", N]], [["OUT", V]], "Shift left by N bits"),
  box("SHR", [["IN", N], ["N", N]], [["OUT", V]], "Shift right by N bits"),
  box("INT_TO_REAL", [["IN", N]], [["OUT", V]], "Convert"),
  box("REAL_TO_INT", [["IN", N]], [["OUT", V]], "Convert, rounded"),
  box("DINT_TO_INT", [["IN", N]], [["OUT", V]], "Convert"),
  box("INT_TO_DINT", [["IN", N]], [["OUT", V]], "Convert"),
  box("TIME_TO_DINT", [["IN", N]], [["OUT", V]], "Time to milliseconds"),
  box("DINT_TO_TIME", [["IN", N]], [["OUT", V]], "Milliseconds to time"),
];
const byFn = Object.fromEntries(BOXES.map((b) => [b.fn, b]));

export const BITS = [
  { t: "no", hint: "Normally open contact: passes when on" },
  { t: "nc", hint: "Normally closed contact: passes when off" },
  { t: "pos", hint: "Rising edge: passes for one scan when it goes on" },
  { t: "neg", hint: "Falling edge: passes for one scan when it goes off" },
  { t: "coil", hint: "Coil: on while the rung is on" },
  { t: "ncoil", hint: "Negated coil: on while the rung is off" },
  { t: "set", hint: "Set coil: switches on and stays on" },
  { t: "rst", hint: "Reset coil: switches off and stays off" },
];
const bitHint = Object.fromEntries(BITS.map((b) => [b.t, b.hint]));

const of = (...fns) => fns.map((f) => byFn[f]);
export const GROUPS = [
  { name: "Bit", items: BITS },
  { name: "Timer / counter", items: of("TON", "TOF", "TP", "TONR", "CTU", "CTD", "CTUD", "R_TRIG", "F_TRIG", "SR", "RS") },
  { name: "Compare", items: of("EQ", "NE", "GT", "GE", "LT", "LE", "INRANGE") },
  { name: "Math", items: of("ADD", "SUB", "MUL", "DIV", "MOD", "ABS", "NEG", "SQRT", "MIN", "MAX", "LIMIT", "SCALE") },
  { name: "Move / logic", items: of("MOVE", "SEL", "AND", "OR", "XOR", "NOT", "SHL", "SHR", "INT_TO_REAL", "REAL_TO_INT", "DINT_TO_INT", "INT_TO_DINT", "TIME_TO_DINT", "DINT_TO_TIME") },
];

/** Definition of a box element, own blocks included. */
export function boxDef(fn, blocks = []) {
  if (byFn[fn]) return byFn[fn];
  const b = blocks.find((x) => x.name.toLowerCase() === String(fn).toLowerCase());
  if (!b) return { t: "box", fn, ins: [], outs: [], hint: "Unknown block" };
  const ports = (kind) => b.vars.filter((v) => v.kind === kind).map((v) => [v.name, v.type, kind === "input"]);
  return { t: "box", fn: b.name, ins: ports("input"), outs: ports("output"), hint: "Own block: runs while the rung is on", inst: true, own: true };
}
export const isCoil = (e) => ["coil", "ncoil", "set", "rst"].includes(e.t);
export const elementHint = (e, blocks) => (e.t === "box" ? boxDef(e.fn, blocks).hint : bitHint[e.t] || "");

/** New element for a toolbar entry. */
export function makeElement(def) {
  if (def.t !== "box") return { id: newId(), t: def.t, v: "" };
  return { id: newId(), t: "box", fn: def.fn, ...(def.inst ? { inst: "" } : {}), in: {}, out: {} };
}
