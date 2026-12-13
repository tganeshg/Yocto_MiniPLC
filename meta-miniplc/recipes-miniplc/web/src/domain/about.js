/*
 * domain/about.js --- wording of the About page (the same as the display's About tab,
 * miniplc-hmi menu.c about_create), the licenses page and Diagnostics. No React here.
 */

const MONTHS = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];

/** "2026-12-13" -> "13 Dec 2026"; "" when unknown. */
export function fmtDate(d) {
  const m = /^(\d{4})-(\d{2})-(\d{2})/.exec(d || "");
  return m ? `${Number(m[3])} ${MONTHS[Number(m[2]) - 1]} ${m[1]}` : "";
}

/** "Model FX-100 · rev R1" */
export function modelLine(a) {
  return [a.model && `Model ${a.model}`, a.hwRev && `rev ${a.hwRev}`].filter(Boolean).join(" · ");
}

/** "2026-12-13T05:12:00Z" -> "2026-12-13 05:12 UTC"; "" when unknown. */
export function fmtBuildTime(t) {
  const m = /^(\d{4}-\d{2}-\d{2})T(\d{2}:\d{2})/.exec(t || "");
  return m ? `${m[1]} ${m[2]} UTC` : t || "";
}

/** The line under the build date (Diagnostics). */
export function buildNote(d) {
  if (!d.release) return "no release file";
  if (d.partsDiffer) return `${d.partsDiffer} part${d.partsDiffer === 1 ? "" : "s"} changed since`;
  return `${d.parts.length} parts, all from this build`;
}

/** Running column: { text, cls } for one part. */
export function runText(p) {
  if (p.running === null || p.running === undefined) return { text: "–", cls: "text-secondary" };
  if (p.services.length > 1) {
    const t = p.services.map((s) => (s ? "yes" : "no")).join(" / ");
    return { text: t, cls: p.running === true ? "text-success" : "text-warning" };
  }
  return p.running ? { text: "yes", cls: "text-success" } : { text: "no", cls: "text-danger" };
}

/** Components whose name or license contains q (case ignored). */
export function filterComponents(list, q) {
  const s = (q || "").trim().toLowerCase();
  return s ? list.filter((c) => c.name.toLowerCase().includes(s) || (c.license || "").toLowerCase().includes(s)) : list;
}

/** License files in the order to show: the component's own first, then generic ones. */
export function licenseFiles(c) {
  const own = c.files.filter((f) => !f.startsWith("generic_"));
  return [...own, ...c.files.filter((f) => f.startsWith("generic_"))];
}

/** "generic_GPL-2.0-only" -> "GPL-2.0-only"; other names unchanged. */
export const fileLabel = (f) => f.replace(/^generic_/, "");

/** A package version as people write it: "5.15.92+gitAUTOINC+509f4b9d68_14b3" -> "5.15.92",
 * "0+gitAUTOINC+11a4fefe69" -> "git 11a4fef", "1.35.0" unchanged. */
export function cleanVersion(v) {
  const m = /^(.*?)\+git(?:AUTOINC\+)?([0-9a-f]{7})?/.exec(v || "");
  if (!m) return v || "";
  return m[1] && m[1] !== "0" ? m[1] : m[2] ? `git ${m[2]}` : "git";
}
