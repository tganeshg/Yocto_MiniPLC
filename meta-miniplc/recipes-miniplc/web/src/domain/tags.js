/*
 * domain/tags.js --- how tags are shown. No React, no HTTP.
 */

const REASON = {
  "no-connection": "no connection",
  "rejected": "refused by the device",
  "bad-type": "value has the wrong type",
  "out-of-range": "value does not fit its type",
  "interrupted": "driver stopped while storing",
};

export function ageText(ms) {
  if (ms == null) return "never";
  if (ms < 1000) return "now";
  const s = Math.floor(ms / 1000);
  if (s < 60) return `${s} s`;
  if (s < 3600) return `${Math.floor(s / 60)} min`;
  if (s < 86400) return `${Math.floor(s / 3600)} h`;
  return `${Math.floor(s / 86400)} d`;
}

/** Badge for a tag's quality: { color, text, hint }. */
export function qualityBadge(t) {
  const age = ageText(t?.ageMs);
  switch (t?.quality) {
    case "good":    return { color: "success", text: "good", hint: `Updated ${age === "now" ? "just now" : `${age} ago`}` };
    case "stale":   return { color: "warning", text: "stale", hint: `No new value for ${age}` };
    case "bad":     return { color: "danger", text: "bad", hint: `${REASON[t.reason] || t.reason || "read failed"}; last good value: ${age === "never" ? "none" : `${age} old`}` };
    case "waiting": return { color: "secondary", text: "waiting", hint: "Not read yet" };
    default:        return { color: "secondary", text: "—", hint: "" };
  }
}
export const reasonText = (t) => (t?.quality === "bad" ? REASON[t.reason] || t.reason : "");

const num = (n) => Number(n).toLocaleString(undefined, { maximumFractionDigits: 6 });

function one(t, value, raw) {
  if (value == null && raw == null) return "—";
  if (t.type === "bool") return value ? "ON" : "OFF";
  if (t.type === "string") return JSON.stringify(value);
  // 64-bit integers: the exact text, unless scaling applies.
  if (typeof raw === "string" && t.scale === 1 && t.offset === 0) return raw;
  return value == null ? "—" : num(value);
}

/** Display text of a tag's value, without the unit. `max` elements of an array. */
export function valueText(t, max = 4) {
  if (!t || (t.value == null && t.raw == null)) return "—";
  if (!Array.isArray(t.value)) return one(t, t.value, t.raw);
  const parts = t.value.slice(0, max).map((v, i) => one(t, v, t.raw?.[i]));
  return `[${parts.join(", ")}${t.value.length > max ? ", …" : ""}]`;
}
export function rawText(t) {
  if (!t || t.raw == null) return "—";
  return Array.isArray(t.raw) ? `[${t.raw.join(", ")}]` : String(t.raw);
}

const TYPE = {
  bool: "bool", bit: "bool", uint16: "u16", int16: "i16", uint32: "u32", int32: "i32",
  uint64: "u64", int64: "i64", float32: "f32", float64: "f64", string: "string",
};

/**
 * The tag of each reading of a driver, by reading id. Tags keep the order of the
 * readings, so equal address and type is settled by order (the drivers find theirs
 * the same way).
 */
export function tagsOfReadings(reads, tags, source) {
  const mine = (tags || []).filter((t) => t.source === source);
  const out = {};
  let from = 0;
  for (const r of reads || []) {
    if (!r.enabled) continue;
    const i = mine.findIndex((t, k) => k >= from && t.address === Number(r.poolAddress) && t.type === TYPE[r.dataType]);
    if (i < 0) continue;
    out[r.id] = mine[i];
    from = i + 1;
  }
  return out;
}

/** "0:Off;1:Run" -> { 0: "Off", 1: "Run" } */
export function parseEnum(str) {
  const map = {};
  String(str || "").split(";").forEach((pair) => {
    const [k, ...rest] = pair.split(":");
    if (k !== "" && rest.length) map[Number(k)] = rest.join(":");
  });
  return map;
}

/** Value text with a Modbus reading's enum labels applied. */
export function enumText(t, enumStr) {
  const map = parseEnum(enumStr);
  const raw = t?.raw;
  if (!t || raw == null || Array.isArray(raw) || Object.keys(map).length === 0) return valueText(t);
  const label = map[Number(raw)];
  if (label === undefined) return valueText(t);
  return t.type === "bool" ? label : `${raw} (${label})`;
}

/** Same rule as the firmware: the last part of a tag id from a reading's name. */
export function slug(name) {
  return String(name || "").toLowerCase().replace(/[^a-z0-9]+/g, "_").replace(/^_+|_+$/g, "");
}
export const deviceNameOk = (s) => typeof s === "string" && /^[a-z][a-z0-9_]{0,19}$/.test(s) && !["sys", "plc", "io", "mqtt"].includes(s);
