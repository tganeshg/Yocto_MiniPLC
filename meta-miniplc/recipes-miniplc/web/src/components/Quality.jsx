import { qualityBadge, reasonText, ageText } from "../domain/tags.js";

/* Quality badge of a tag, with the reason or age beside it when not good. */
export function Quality({ tag, wrap }) {
  if (!tag) return <span className="text-secondary">—</span>;
  const b = qualityBadge(tag);
  const extra = tag.quality === "bad" ? reasonText(tag) : tag.quality === "stale" ? ageText(tag.ageMs) : "";
  return (
    <span title={b.hint} className={wrap ? "" : "text-nowrap"}>
      <span className={`badge text-bg-${b.color}`}>{b.text}</span>
      {extra && <span className="text-secondary small ms-1">{extra}</span>}
    </span>
  );
}

/* A value dimmed unless its tag is good: the last good value is still shown, but
 * never as if it were current. */
export function TagValue({ tag, text, unit }) {
  if (!tag) return <span className="text-secondary">—</span>;
  const dim = tag.quality !== "good" ? "opacity-50" : "";
  const u = unit ?? tag.unit;
  return (
    <span className={`text-nowrap ${dim}`}>
      {text}
      {u && text !== "—" && <span className="text-secondary fw-normal small ms-1">{u}</span>}
    </span>
  );
}
