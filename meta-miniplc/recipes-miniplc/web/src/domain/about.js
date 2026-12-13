/*
 * domain/about.js --- wording of the About page, the same as the display's About tab
 * (miniplc-hmi menu.c about_create). No React here.
 */

/** "2026-12-13T05:12:00Z" -> "2026-12-13 05:12 UTC"; "" when unknown. */
export function fmtBuildTime(t) {
  const m = /^(\d{4}-\d{2}-\d{2})T(\d{2}:\d{2})/.exec(t || "");
  return m ? `${m[1]} ${m[2]} UTC` : t || "";
}

/** The line under the build date. */
export function buildNote(a) {
  if (!a.release) return "no release file";
  if (a.partsDiffer) return `${a.partsDiffer} part${a.partsDiffer === 1 ? "" : "s"} changed since`;
  return `${a.parts.length} parts, all from this build`;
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
