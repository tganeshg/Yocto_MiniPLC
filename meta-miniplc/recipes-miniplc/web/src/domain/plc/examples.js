/*
 * domain/plc/examples.js --- ready-made programs for this device's inputs and outputs.
 * Each returns { program, globals, tests, blocks }; names are made unique when added.
 */
import { newId } from "./project.js";

const el = (t, v) => ({ id: newId(), t, v });
const bx = (fn, inp, out = {}, inst) => ({ id: newId(), t: "box", fn, ...(inst ? { inst } : {}), in: inp, out });
const ser = (...items) => ({ t: "ser", items });
const par = (...b) => ({ t: "par", branches: b });
const rung = (comment, ...items) => ({ id: newId(), comment, logic: ser(...items) });
const V = (name, type, extra = {}) => ({ name, type, kind: "local", init: "", comment: "", ...extra });
const prog = (name, lang, body) => ({ name, lang, every: 1, enabled: true, vars: [], ...body });

export const EXAMPLES = [
  {
    title: "Motor start / stop", note: "Seal-in contact, stop has priority",
    make: () => ({
      program: prog("Motor_LD", "LD", {
        vars: [V("run", "BOOL")],
        rungs: [
          rung("di1 starts, di2 stops. The motor keeps itself on.",
            par(ser(el("no", "io.di1")), ser(el("no", "run"))), el("nc", "io.di2"), el("coil", "run")),
          rung("Motor contactor", el("no", "run"), el("coil", "io.do1")),
        ],
      }),
      tests: [
        { name: "Motor seals in", steps: [{ set: { "io.di1": true }, scans: 1, expect: { "io.do1": true } }, { set: { "io.di1": false }, scans: 5, expect: { "io.do1": true } }] },
        { name: "Stop has priority", steps: [{ set: { "io.di1": true, "io.di2": true }, scans: 2, expect: { "io.do1": false } }] },
      ],
    }),
  },
  {
    title: "Blinking light", note: "Two timers",
    make: () => ({
      program: prog("Blink_LD", "LD", {
        vars: [V("t_off", "TON"), V("t_on", "TON")],
        rungs: [
          rung("Off time", el("nc", "t_on.Q"), bx("TON", { PT: "T#500ms" }, {}, "t_off"), el("coil", "io.do4")),
          rung("On time", el("no", "t_off.Q"), bx("TON", { PT: "T#500ms" }, {}, "t_on")),
        ],
      }),
      tests: [{ name: "Blinks", steps: [{ ms: 400, expect: { "io.do4": false } }, { ms: 300, expect: { "io.do4": true } }, { ms: 500, expect: { "io.do4": false } }] }],
    }),
  },
  {
    title: "Part counter", note: "Counter with limit and reset",
    make: () => ({
      globals: [V("parts", "DINT", { comment: "Parts counted", retain: true })],
      program: prog("Counter_LD", "LD", {
        vars: [V("c1", "CTU")],
        rungs: [
          rung("di3 counts, di4 resets, do3 = 10 parts", el("no", "io.di3"), bx("CTU", { R: "io.di4", PV: "10" }, { CV: "plc.parts" }, "c1"), el("coil", "io.do3")),
        ],
      }),
      tests: [{ name: "Counts edges", steps: [{ set: { "io.di3": true }, scans: 3, expect: { "plc.parts": 1 } }, { set: { "io.di3": false }, scans: 1 }, { set: { "io.di3": true }, scans: 1, expect: { "plc.parts": 2 } }] }],
    }),
  },
  {
    title: "Tank level", note: "Structured text with hysteresis",
    make: () => ({
      globals: [V("level", "REAL", { init: "50.0", unit: "%", comment: "Simulated tank level" }), V("level_alarm", "BOOL")],
      program: prog("Tank_ST", "ST", {
        vars: [V("pump", "BOOL"), V("LOW", "REAL", { kind: "const", init: "20.0" }), V("HIGH", "REAL", { kind: "const", init: "80.0" })],
        source: "// The pump starts below LOW and runs until HIGH.\nIF level < LOW THEN\n  pump := TRUE;\nELSIF level > HIGH THEN\n  pump := FALSE;\nEND_IF;\n\n// Pretend tank: fills while the pump runs, empties while not.\nIF pump THEN\n  level := level + 0.05;\nELSE\n  level := level - 0.02;\nEND_IF;\n\nio.do2 := pump;\nlevel_alarm := level < 10.0 OR level > 90.0;\n",
      }),
      tests: [{ name: "Stays between the limits", steps: [{ ms: 120000, expect: { "plc.level": { min: 19, max: 81 }, "plc.level_alarm": false } }] }],
    }),
  },
  {
    title: "Traffic light", note: "Structured text with CASE and a timer",
    make: () => ({
      program: prog("Traffic_ST", "ST", {
        vars: [V("step", "INT"), V("t1", "TON"), V("wait", "TIME")],
        source: "// Red -> green -> yellow -> red\nCASE step OF\n  0: wait := T#5s;   // red\n  1: wait := T#4s;   // green\n  2: wait := T#1s;   // yellow\nEND_CASE;\n\nt1(IN := NOT t1.Q, PT := wait);\nIF t1.Q THEN\n  step := (step + 1) MOD 3;\nEND_IF;\n\nio.do1 := step = 0;\nio.do2 := step = 2;\nio.do3 := step = 1;\n",
      }),
      tests: [{ name: "Sequence", steps: [{ scans: 1, expect: { "io.do1": true } }, { ms: 5500, expect: { "io.do1": false, "io.do3": true } }, { ms: 4000, expect: { "io.do2": true } }] }],
    }),
  },
];
