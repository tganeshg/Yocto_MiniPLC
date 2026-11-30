// node tests/web/plc_ladder_test.mjs : draws every rung of every PLC example with every
// possible selection (element, gap, whole rung, a place that is gone); no device, no
// browser. Needs `npm ci` in recipes-miniplc/web.
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createRequire } from "node:module";
import { fileURLToPath, pathToFileURL } from "node:url";

const web = fileURLToPath(new URL("../../recipes-miniplc/web/", import.meta.url));
const esbuild = createRequire(join(web, "package.json"))("esbuild");

const entry = `
import assert from "node:assert";
import { createElement as h } from "react";
import { renderToString } from "react-dom/server";
import { Rung } from "./src/components/plc/LadderEditor.jsx";
import { EXAMPLES } from "./src/domain/plc/examples.js";
import { newRung } from "./src/domain/plc/project.js";

const noop = () => {};
let n = 0, rungs = 0;
const draw = (rung, blocks, selected, online) => {
  n++;
  return renderToString(h(Rung, { rung, ri: 0, count: 1, blocks, selected, onSelect: noop, onDrop: noop, onDragEl: noop,
    readOnly: online, probe: online ? () => true : null, live: online ? () => ({ v: 1, type: "BOOL" }) : null,
    errs: new Set(), dragging: false, minW: 600 }));
};
const places = (node, path = [], els = [], gaps = []) => {
  if (node.t === "ser") { node.items.forEach((x, i) => places(x, [...path, "items", i], els, gaps)); for (let i = 0; i <= node.items.length; i++) gaps.push([path, i]); }
  else if (node.t === "par") node.branches.forEach((x, i) => places(x, [...path, "branches", i], els, gaps));
  else els.push(path);
  return { els, gaps };
};
const all = [{ blocks: [], rungs: [newRung()] }];
for (const x of EXAMPLES) {
  const e = x.make(), blocks = e.blocks || [];
  for (const u of [e.program, ...blocks]) if (u && u.rungs) all.push({ blocks, rungs: u.rungs });
}
for (const { blocks, rungs: list } of all) for (const rung of list) {
  rungs++;
  const { els, gaps } = places(rung.logic);
  for (const online of [false, true]) {
    const count = (sel, cls) => (draw(rung, blocks, sel, online).match(new RegExp(cls, "g")) || []).length;
    assert.equal(count(null, "is-sel"), 0);
    assert.equal(count({ rung: 0, path: null }, "plc-rung[^\\"]* is-sel"), 1);   // was: white page
    assert.equal(count({ rung: 0, path: null }, "plc-el is-sel"), 0);
    for (const path of els) assert.equal(count({ rung: 0, path }, "plc-el is-sel"), 1);
    for (const [path, index] of gaps) if (!online) assert.equal(count({ rung: 0, path, index }, "is-over"), 1);
    draw(rung, blocks, { rung: 0, path: ["items", 99, "branches", 7] }, online);
    draw(rung, blocks, { rung: 7, path: null }, online);
  }
}
console.log("plc ladder: ok,", rungs, "rungs,", n, "drawings");
`;

const dir = mkdtempSync(join(tmpdir(), "plc-ladder-"));
try {
  const out = join(dir, "t.cjs");
  await esbuild.build({ stdin: { contents: entry, resolveDir: web, loader: "js" }, bundle: true, platform: "node", format: "cjs", outfile: out, jsx: "automatic", logLevel: "error" });
  await import(pathToFileURL(out));
} finally {
  rmSync(dir, { recursive: true, force: true });
}
