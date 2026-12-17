/*
 * domain/mqtt.js --- how MQTT settings and status are shown. No React, no HTTP.
 * The device checks everything again on save (the publisher's own parser); the
 * checks here only point at a problem before Save.
 */

export const METHODS = [
  { id: "periodic", label: "Periodic" },
  { id: "bit", label: "Trigger bit" },
  { id: "leave_range", label: "Value leaves a range" },
  { id: "enter_range", label: "Value enters a range" },
];
export const METHOD_LABEL = Object.fromEntries(METHODS.map((m) => [m.id, m.label]));
export const EDGES = [
  { id: "rising", label: "0 → 1 (rising)" },
  { id: "falling", label: "1 → 0 (falling)" },
  { id: "both", label: "Both" },
];
export const REG_TYPES = ["u16", "i16", "u32", "i32", "f32"];

const ERR_TEXT = {
  dns: "Host name not found",
  refused: "Connection refused",
  auth: "Login refused",
  tls: "TLS failed",
  timeout: "No answer from the broker",
  lost: "Connection lost",
  protocol: "Protocol error",
  other: "Error",
};

/** Badge of the connection: { color, text, dot } (dot: ok | warn | err | off). */
export function mqttBadge(st) {
  if (!st) return { color: "secondary", text: "No answer", dot: "off" };
  if (st.state === "connected") return { color: "success", text: "Connected", dot: "ok" };
  if (st.state === "connecting") return { color: "warning", text: "Connecting", dot: "warn" };
  if (st.state === "error") return { color: "danger", text: ERR_TEXT[st.err] || "Error", dot: "err" };
  if (st.state === "stopped") return { color: "danger", text: "Publisher not running", dot: "err" };
  return { color: "secondary", text: "Disabled", dot: "off" };
}

export const refText = (r) => (!r ? "—" : r.tag != null
  ? `${r.tag}${r.bit != null ? ` bit ${r.bit}` : ""}`
  : `R${r.register}${r.bit != null ? ` bit ${r.bit}` : ""}${r.type && r.type !== "u16" ? ` (${r.type})` : ""}`);

const n = (x) => Number(x).toLocaleString(undefined, { maximumFractionDigits: 6 });

/** One line of what a rule does: "every 60 s", "io.di1 rising", "level < 20 or > 100". */
export function ruleSummary(r) {
  switch (r.method) {
    case "periodic": return `every ${r.periodSec} s${r.align ? ", on the clock" : ""}`;
    case "bit": return `${refText(r.trigger)} ${r.edge}`;
    case "leave_range": return `${refText(r.control)} < ${n(r.low)} or > ${n(r.high)}`;
    case "enter_range": return `${refText(r.control)} back in ${n(r.low)} … ${n(r.high)}`;
    default: return r.method;
  }
}

export function dataSummary(r) {
  const t = r.data?.tags?.length || 0, g = r.data?.registers?.length || 0;
  const parts = [];
  if (r.data?.tags?.includes("*")) parts.push("all tags");
  else if (t) parts.push(r.data.tags.length <= 2 ? r.data.tags.join(", ") : `${t} tag items`);
  if (g) parts.push(`${g} register range${g === 1 ? "" : "s"}`);
  return parts.join(" + ") || "nothing";
}

export const topicOk = (s) => s === "" || (/^[^\s+#]+$/.test(s) && !s.startsWith("/") && !s.endsWith("/") && !s.includes("//"));
export const ruleNameOk = (s) => /^[a-z0-9_-]{1,32}$/.test(s);

/** Full topic of a rule, as the publisher builds it. */
export function fullTopic(cfg, r) {
  const base = cfg.baseTopic || cfg.defaults?.baseTopic || "flexidon";
  return `${base}/${r.topic || `data/${r.name || "…"}`}`;
}

/** Problems that stop a rule from being accepted, as short sentences. */
export function ruleProblems(r, all, limits) {
  const p = [];
  if (!ruleNameOk(r.name)) p.push("Name: 1 to 32 of a-z 0-9 _ -");
  else if (all.some((o) => o !== r && o._key !== r._key && o.name === r.name)) p.push("Name already used by another rule");
  if (!topicOk(r.topic || "")) p.push("Topic: no spaces, + or #, no empty level, no / at either end");
  if (r.method === "periodic" && !(r.periodSec >= (limits?.periodMinSec ?? 1) && r.periodSec <= (limits?.periodMaxSec ?? 3600)))
    p.push("Period: 1 to 3600 s");
  if (r.method === "bit" && !refOk(r.trigger, true)) p.push("Trigger: pick a tag, or a register with a bit 0-15");
  if (r.method.endsWith("range")) {
    if (!refOk(r.control, false)) p.push("Control value: pick a tag or a register");
    if (!(Number(r.low) < Number(r.high))) p.push("Low must be below high");
    if (Number(r.hysteresis) < 0) p.push("Hysteresis cannot be negative");
    else if (Number(r.low) + Number(r.hysteresis) > Number(r.high) - Number(r.hysteresis)) p.push("Hysteresis too large for the range");
  }
  const regs = (r.data?.registers || []).reduce((s, g) => s + Number(g.count || 0), 0);
  if (!(r.data?.tags?.length) && !(r.data?.registers?.length)) p.push("Data: at least one tag or register range");
  if ((r.data?.tags?.length || 0) > (limits?.tagItems ?? 64)) p.push("Data: at most 64 tag items");
  if (regs > (limits?.registers ?? 256)) p.push("Data: at most 256 registers in all");
  for (const g of r.data?.registers || [])
    if (!(g.start >= 0 && g.count >= 1 && g.start + g.count <= 50000)) { p.push("Data: a register range is outside 0-49999"); break; }
  return p;
}

function refOk(ref, bitNeeded) {
  if (!ref) return false;
  if (ref.tag != null) return /^[a-z0-9_]+\.[a-z0-9_.]+$/.test(ref.tag) && (ref.bit == null || (ref.bit >= 0 && ref.bit <= 31));
  if (!(ref.register >= 0 && ref.register < 50000)) return false;
  if (bitNeeded) return ref.bit == null || (ref.bit >= 0 && ref.bit <= 15);
  return true;
}

/** A new rule of a method, with sensible first values. */
export function blankRule(method, name) {
  const base = { name, enabled: true, topic: "", method, data: { tags: [], registers: [] } };
  if (method === "periodic") return { ...base, periodSec: 60, align: true };
  if (method === "bit") return { ...base, trigger: { tag: "io.di1" }, edge: "rising" };
  return { ...base, control: { tag: "" }, low: 20, high: 100, hysteresis: 0 };
}

/** Keep only the fields of the chosen method (what the device stores). */
export function cleanRule(r) {
  const { _key, name, enabled, topic, method, data } = r;
  const out = { _key, name, enabled, topic: topic || "", method, data: { tags: data?.tags || [], registers: (data?.registers || []).map((g) => ({ start: Number(g.start), count: Number(g.count) })) } };
  if (method === "periodic") Object.assign(out, { periodSec: Number(r.periodSec ?? 60), align: r.align !== false });
  else if (method === "bit") Object.assign(out, { trigger: r.trigger || { tag: "" }, edge: r.edge || "rising" });
  else Object.assign(out, { control: r.control || { tag: "" }, low: Number(r.low ?? 0), high: Number(r.high ?? 100), hysteresis: Number(r.hysteresis ?? 0) });
  return out;
}

/** Groups of the tag table in order: ["sys", "io", "plc", "meter1", ...]. */
export function tagGroups(tags) {
  const g = [];
  for (const t of tags || []) {
    const d = t.id.split(".")[0];
    if (!g.includes(d)) g.push(d);
  }
  return g;
}

export function relTimeMs(ms) {
  if (!ms) return "never";
  const s = Math.floor((Date.now() - ms) / 1000);
  if (s < 2) return "just now";
  if (s < 60) return `${s} s ago`;
  if (s < 3600) return `${Math.floor(s / 60)} min ago`;
  if (s < 86400) return `${Math.floor(s / 3600)} h ago`;
  return `${Math.floor(s / 86400)} d ago`;
}

/** Is a number inside low..high now (for the editor's live hint)? */
export const inside = (v, lo, hi) => v != null && v >= Number(lo) && v <= Number(hi);

// ---- Sparkplug B (design 04) ----------------------------------------------------

/** Sparkplug ids are topic levels: 1 to 64 printable characters, no spaces, / + or #. */
export const spbIdOk = (s, mayBeEmpty) => (s === "" ? !!mayBeEmpty : s.length <= 64 && /^[\x21-\x7e]+$/.test(s) && !/[/+#]/.test(s));

/** Badge of the Sparkplug service from its status: { color, text, dot }. */
export function spbBadge(st) {
  if (st?.state === "online") return { color: "success", text: "Online", dot: "ok" };
  if (st?.state === "waiting for host") return { color: "warning", text: "Waiting for the primary host", dot: "warn" };
  return mqttBadge(st);
}

export const SPB_NODE_GROUPS = ["sys", "io", "plc"];

/**
 * What a Sparkplug host will see, from the tags there are now (the device does the
 * same from its tag table): { node: [metric names], devices: [{ name, metrics }] }.
 */
const itemMatches = (item, id) => item === "*" || (item.endsWith(".*") ? id.startsWith(item.slice(0, -1)) : item === id);

/** The births as the publisher makes them: the tags of the enabled rules. */
export function spbPreview(spb, tags) {
  const node = [], devs = new Map();
  const items = (spb?.rules || []).filter((r) => r.enabled).flatMap((r) => r.data?.tags || []);
  for (const t of tags || []) {
    const dot = t.id.indexOf(".");
    const g = dot < 0 ? t.id : t.id.slice(0, dot);
    if (!items.some((x) => itemMatches(x, t.id))) continue;
    const isNode = dot < 0 || SPB_NODE_GROUPS.includes(g);
    const base = (isNode ? t.id : t.id.slice(dot + 1)).replaceAll(".", "/");
    const names = t.count > 1 ? Array.from({ length: t.count }, (_, i) => `${base}/${i}`) : [base];
    if (isNode) node.push(...names);
    else {
      if (!devs.has(g)) devs.set(g, []);
      devs.get(g).push(...names);
    }
  }
  return { node, devices: [...devs].map(([name, metrics]) => ({ name, metrics })) };
}

// ---- Sparkplug B publish rules (design 04 §7.3) ------------------------------------
// The four JSON methods (METHODS, ruleSummary, ruleProblems), without a topic and
// without registers: Sparkplug B sends tags.

/** A new Sparkplug rule: blankRule without topic and registers. */
export function spbBlankRule(method, name) {
  const { topic, ...r } = blankRule(method, name);
  return { ...r, data: { tags: [] } };
}

/** cleanRule without topic and registers. */
export function spbCleanRule(r) {
  const { topic, ...out } = cleanRule(r);
  return { ...out, data: { tags: out.data.tags } };
}
