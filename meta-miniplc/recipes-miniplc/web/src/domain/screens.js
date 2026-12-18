/*
 * domain/screens.js --- Screens (design 05): object types, defaults, checks before
 * saving, the display's look, and pictures in the display's format. No React, no HTTP.
 *
 * The device checks everything again on save (screens-common/screens_config.c and
 * plc-firmware api/rest_screens.c); the checks here only say it earlier, at the object.
 * Keep FIELDS in step with FIELDS in screens_config.c.
 */

export const CANVAS_W = 716;
export const CANVAS_H = 400;
export const MIN_SIZE = 8;
export const MAX_PAGES = 128;
export const MAX_OBJECTS = 64;
export const TEXT_SIZES = [14, 16, 24, 32, 48];
export const TREND_COLORS = ["#3b9eff", "#4caf50", "#f0a030", "#d05ce3"];

/* The display's dark palette (miniplc-hmi menu.c), for the canvas and the preview. */
export const LOOK = {
  bg: "#12151a", card: "#1c2028", border: "#2c323c", accent: "#3b9eff", text: "#e6e8ee",
  muted: "#8a92a0", green: "#4caf50", yellow: "#f0a030", red: "#f44336", off: "#4a515c",
};

/* What each type needs (N) or may have (M), as in screens_config.c. */
const N = 2, M = 1;
const F = (text, tag, tags, label, unit, decimals, size, color, lamp, range, bands, minutes, picture, action) =>
  ({ text, tag, tags, label, unit, decimals, size, color, lamp, range, bands, minutes, picture, action });
export const FIELDS = {
  text:       F(N, 0, 0, 0, 0, 0, M, M, 0, 0, 0, 0, 0, 0),
  number:     F(0, N, 0, M, M, M, M, M, 0, 0, 0, 0, 0, 0),
  text_value: F(0, N, 0, M, 0, 0, M, M, 0, 0, 0, 0, 0, 0),
  lamp:       F(0, N, 0, M, 0, 0, M, 0, M, 0, 0, 0, 0, 0),
  bar:        F(0, N, 0, M, M, M, 0, M, 0, N, 0, 0, 0, 0),
  gauge:      F(0, N, 0, M, M, M, 0, 0, 0, N, M, 0, 0, 0),
  trend:      F(0, 0, N, M, 0, 0, 0, 0, 0, N, 0, M, 0, 0),
  picture:    F(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, N, 0),
  button:     F(0, N, 0, N, 0, 0, 0, M, 0, 0, 0, 0, 0, N),
  input:      F(0, N, 0, M, M, M, M, 0, 0, N, 0, 0, 0, 0),
};

/* Toolbox: type, name, icon, size when dropped, settings when dropped. */
export const TYPES = [
  { type: "text", name: "Text", icon: "bi-fonts", w: 200, h: 30, init: { text: "Text", size: 16 } },
  { type: "number", name: "Number", icon: "bi-123", w: 160, h: 56, init: { tag: "", label: "Value", size: 24 } },
  { type: "text_value", name: "Text value", icon: "bi-card-text", w: 220, h: 56, init: { tag: "", label: "Text value", size: 24 } },
  { type: "lamp", name: "Lamp", icon: "bi-circle-fill", w: 180, h: 30, init: { tag: "", label: "Lamp", size: 16, onColor: "#4caf50", offColor: "#4a515c" } },
  { type: "bar", name: "Bar", icon: "bi-bar-chart-steps", w: 300, h: 44, init: { tag: "", label: "", min: 0, max: 100 } },
  { type: "gauge", name: "Gauge", icon: "bi-speedometer", w: 200, h: 200, init: { tag: "", label: "", min: 0, max: 100 } },
  { type: "trend", name: "Trend", icon: "bi-graph-up", w: 360, h: 180, init: { tags: [""], label: "", min: 0, max: 100, minutes: 1 } },
  { type: "picture", name: "Picture", icon: "bi-image", w: 200, h: 120, init: { picture: "" } },
  { type: "button", name: "Button", icon: "bi-hand-index", w: 160, h: 50, init: { tag: "", label: "Button", action: "set", value: 1 } },
  { type: "input", name: "Number input", icon: "bi-input-cursor-text", w: 160, h: 60, init: { tag: "", label: "Value", min: 0, max: 100, size: 24 } },
];
export const TYPE_OF = Object.fromEntries(TYPES.map((t) => [t.type, t]));

export const writes = (o) => o.type === "button" || o.type === "input";
export const usesTag = (o) => FIELDS[o.type]?.tag || FIELDS[o.type]?.tags;
export const tagsOf = (o) => (o.type === "trend" ? o.tags || [] : o.tag != null ? [o.tag] : []);

/* A new object of `type` at x, y, kept inside the canvas. */
export function newObject(type, x, y) {
  const t = TYPE_OF[type];
  const w = Math.min(t.w, CANVAS_W), h = Math.min(t.h, CANVAS_H);
  return { type, ...clampBox({ x: Math.round(x), y: Math.round(y), w, h }), ...structuredClone(t.init) };
}

/* x, y, w, h whole numbers, at least MIN_SIZE, inside the canvas. */
export function clampBox({ x, y, w, h }) {
  w = Math.max(MIN_SIZE, Math.min(CANVAS_W, Math.round(w)));
  h = Math.max(MIN_SIZE, Math.min(CANVAS_H, Math.round(h)));
  x = Math.max(0, Math.min(CANVAS_W - w, Math.round(x)));
  y = Math.max(0, Math.min(CANVAS_H - h, Math.round(y)));
  return { x, y, w, h };
}

const bytes = (s) => new TextEncoder().encode(s || "").length;
const isNum = (v) => typeof v === "number" && Number.isFinite(v);

/* The kinds of tag a type takes, by the tag's type (api/tags.js: bool, u16, f32, string, ...). */
function tagProblem(o, id, tag, field) {
  if (!id) return { field, text: o.type === "trend" ? "choose a tag for each line" : "choose a tag" };
  if (writes(o) && !id.startsWith("plc.")) return { field, text: "the display may only change PLC variables (plc.*)" };
  if (!tag) return null;                                 /* not on the device now: the display shows "no tag" */
  const str = tag.type === "string";
  if (o.type === "text_value" && !str) return null;     /* any value can be shown as text */
  if (o.type !== "text_value" && str) return { field, text: `${id} is text; use a Text value` };
  if (o.type === "input" && tag.type === "bool") return { field, text: `${id} is BOOL; use a button` };
  if (o.type === "button" && o.action === "toggle" && tag.type !== "bool") return { field, text: `toggle needs a BOOL variable; ${id} is ${tag.type}` };
  return null;
}

/* Problems of one object: [{ field, text }]. tagsById: the device's tags; pictures: names. */
export function objectProblems(o, tagsById, pictures) {
  const f = FIELDS[o.type], out = [];
  if (!f) return [{ field: "type", text: "unknown type" }];
  if (f.text && !String(o.text || "").trim()) out.push({ field: "text", text: "enter the text" });
  if (f.text && bytes(o.text) > 128) out.push({ field: "text", text: "at most 128 bytes" });
  if (f.label === N && !String(o.label || "").trim()) out.push({ field: "label", text: "enter the label" });
  if (f.label && bytes(o.label) > 48) out.push({ field: "label", text: "at most 48 bytes" });
  if (f.unit && bytes(o.unit) > 16) out.push({ field: "unit", text: "at most 16 bytes" });
  if (f.tag) { const p = tagProblem(o, o.tag, tagsById[o.tag], "tag"); if (p) out.push(p); }
  if (f.tags) {
    if (!o.tags?.length) out.push({ field: "tags", text: "at least one tag" });
    for (const id of o.tags || []) { const p = tagProblem(o, id, tagsById[id], "tags"); if (p) { out.push(p); break; } }
  }
  if (f.range) {
    if (!isNum(o.min)) out.push({ field: "min", text: "enter a number" });
    if (!isNum(o.max)) out.push({ field: "max", text: "enter a number" });
    else if (isNum(o.min) && !(o.max > o.min)) out.push({ field: "max", text: "must be more than min" });
  }
  if (f.bands) (o.bands || []).forEach((b, i) => {
    if (!isNum(b.from) || !isNum(b.to) || !(b.to > b.from)) out.push({ field: "bands", text: `band ${i + 1}: "to" must be more than "from"` });
    else if (b.from < o.min || b.to > o.max) out.push({ field: "bands", text: `band ${i + 1} must lie between min and max` });
  });
  if (f.lamp && o.limit != null && !isNum(o.limit)) out.push({ field: "limit", text: "enter a number or leave it empty" });
  if (f.picture && !o.picture) out.push({ field: "picture", text: "choose or upload a picture" });
  else if (f.picture && pictures && !pictures.includes(o.picture)) out.push({ field: "picture", text: `'${o.picture}' is not on the device; upload it` });
  if (f.action && o.action === "set" && !isNum(o.value)) out.push({ field: "value", text: "enter the value to set" });
  return out;
}

/* Problems of the whole document, for the list above the canvas: [{ page, index, field, text }]. */
export function problems(pages, tagsById, pictures) {
  const out = [];
  if (pages.length > MAX_PAGES) out.push({ page: -1, index: -1, text: `at most ${MAX_PAGES} pages` });
  pages.forEach((p, pi) => {
    const name = String(p.name || "").trim();
    if (!name) out.push({ page: pi, index: -1, field: "name", text: "the page needs a name" });
    else if (bytes(p.name) > 32) out.push({ page: pi, index: -1, field: "name", text: "page name: at most 32 bytes" });
    if (p.objects.length > MAX_OBJECTS) out.push({ page: pi, index: -1, text: `at most ${MAX_OBJECTS} objects on a page` });
    p.objects.forEach((o, k) => objectProblems(o, tagsById, pictures).forEach((x) => out.push({ page: pi, index: k, ...x })));
  });
  return out;
}

/* "pages[2].objects[5].min: must ..." from the device -> { page, index, field }. */
export function errorPlace(msg) {
  const m = /pages\[(\d+)\](?:\.objects\[(\d+)\])?(?:\.([a-zA-Z]+))?/.exec(msg || "");
  if (!m) return null;
  return { page: Number(m[1]), index: m[2] != null ? Number(m[2]) : -1, field: m[3] || "" };
}

/* The document as the device takes it: only the keys of each type, nothing empty. */
export function toDocument(pages) {
  return {
    version: 1,
    pages: pages.map((p) => ({
      name: String(p.name || "").trim(),
      objects: p.objects.map((o) => {
        const f = FIELDS[o.type], out = { type: o.type, x: o.x, y: o.y, w: o.w, h: o.h };
        const opt = (k) => { if (o[k] != null && o[k] !== "") out[k] = o[k]; };
        if (f.text) out.text = o.text;
        if (f.tag) out.tag = o.tag;
        if (f.tags) out.tags = o.tags;
        if (f.label === N) out.label = o.label; else if (f.label) opt("label");
        if (f.unit) opt("unit");
        if (f.decimals) opt("decimals");
        if (f.size) opt("size");
        if (f.color) opt("color");
        if (f.lamp) { opt("onColor"); opt("offColor"); opt("limit"); }
        if (f.range) { out.min = o.min; out.max = o.max; }
        if (f.bands && o.bands?.length) out.bands = o.bands;
        if (f.minutes) opt("minutes");
        if (f.picture) out.picture = o.picture;
        if (f.action) { out.action = o.action; if (o.action === "set") out.value = o.value; }
        return out;
      }),
    })),
  };
}

/* ---- values as the display shows them (screens_view.c) ------------------------------ */

export function numText(x, decimals) {
  if (x == null || !Number.isFinite(x)) return "--";
  if (decimals != null && decimals !== "") return x.toFixed(decimals);
  return String(Number(x.toPrecision(7)));
}

/* The quality chip's text and color, as on the display; "" when good. */
export function chip(tag) {
  if (!tag) return { text: "no tag", color: LOOK.off };
  const s = Math.floor((tag.ageMs || 0) / 1000);
  switch (tag.quality) {
    case "good": return { text: "good", color: LOOK.green };
    case "stale": return { text: s < 120 ? `stale ${s} s` : `stale ${Math.floor(s / 60)} min`, color: LOOK.yellow };
    case "bad": return {
      text: { "no-connection": "no connection", rejected: "refused", "bad-type": "wrong type", "out-of-range": "out of range" }[tag.reason] || "bad",
      color: LOOK.red,
    };
    default: return { text: tag.value == null ? "no data" : "waiting", color: LOOK.off };
  }
}

export function valueOf(tag) {
  if (!tag || tag.value == null || Array.isArray(tag.value)) return null;
  if (tag.type === "bool") return tag.value ? 1 : 0;
  return typeof tag.value === "number" ? tag.value : null;
}

/* Text of a value with its unit, as the display writes it. */
export function shownValue(o, tag) {
  if (!tag || tag.value == null) return "--";
  if (tag.type === "string") return String(tag.value);
  if (tag.type === "bool") return tag.value ? "ON" : "OFF";
  const v = valueOf(tag);
  return v == null ? "--" : numText(v, o.decimals);
}
export const unitOf = (o, tag) => (o.unit ? o.unit : tag?.unit || "");

/* ---- pictures (screens_config.h): "FXP1", u16 w, u16 h, u32 1, u32 0, RGB565 LE, alpha --- */

export const PICTURE_HEADER = 16;

/* An image file -> the display's format, scaled to fit w x h (aspect kept, not enlarged
 * past the box). Returns { bytes: Uint8Array, width, height }. */
export async function pictureFromFile(file, boxW, boxH) {
  const bmp = await createImageBitmap(file);
  try {
    const k = Math.min(boxW / bmp.width, boxH / bmp.height);
    const w = Math.max(1, Math.min(CANVAS_W, Math.round(bmp.width * k)));
    const h = Math.max(1, Math.min(CANVAS_H, Math.round(bmp.height * k)));
    const c = document.createElement("canvas");
    c.width = w;
    c.height = h;
    const g = c.getContext("2d");
    g.imageSmoothingQuality = "high";
    g.drawImage(bmp, 0, 0, w, h);
    const px = g.getImageData(0, 0, w, h).data;
    const n = w * h, out = new Uint8Array(PICTURE_HEADER + n * 3), dv = new DataView(out.buffer);
    out.set([0x46, 0x58, 0x50, 0x31]);                  /* "FXP1" */
    dv.setUint16(4, w, true);
    dv.setUint16(6, h, true);
    dv.setUint32(8, 1, true);
    for (let i = 0; i < n; i++) {
      const r = px[i * 4], gg = px[i * 4 + 1], b = px[i * 4 + 2];
      dv.setUint16(PICTURE_HEADER + i * 2, ((r >> 3) << 11) | ((gg >> 2) << 5) | (b >> 3), true);
      out[PICTURE_HEADER + n * 2 + i] = px[i * 4 + 3];
    }
    return { bytes: out, width: w, height: h };
  } finally {
    bmp.close();
  }
}

/* A picture file from the device -> ImageData to draw on the canvas, or null. */
export function pictureToImageData(bytes) {
  if (!bytes || bytes.length < PICTURE_HEADER || String.fromCharCode(...bytes.slice(0, 4)) !== "FXP1") return null;
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const w = dv.getUint16(4, true), h = dv.getUint16(6, true), n = w * h;
  if (!w || !h || bytes.length !== PICTURE_HEADER + n * 3) return null;
  const img = new ImageData(w, h);
  for (let i = 0; i < n; i++) {
    const v = dv.getUint16(PICTURE_HEADER + i * 2, true);
    const r = v >> 11, g = (v >> 5) & 63, b = v & 31;
    img.data[i * 4] = (r << 3) | (r >> 2);
    img.data[i * 4 + 1] = (g << 2) | (g >> 4);
    img.data[i * 4 + 2] = (b << 3) | (b >> 2);
    img.data[i * 4 + 3] = bytes[PICTURE_HEADER + n * 2 + i];
  }
  return img;
}

/* A file name -> a free picture name (a-z 0-9 _ -, up to 32). */
export function pictureName(fileName, taken) {
  let base = String(fileName || "picture").replace(/\.[^.]*$/, "").toLowerCase().replace(/[^a-z0-9_-]+/g, "-").replace(/^-+|-+$/g, "") || "picture";
  base = base.slice(0, 28);
  let name = base;
  for (let i = 2; taken.includes(name); i++) name = `${base}-${i}`;
  return name;
}
