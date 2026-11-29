/*
 * api/tags.js --- tags: every reading of every driver, with quality and age.
 *
 *   GET  /api/tags                  -> { generation, tags: [descriptor] }
 *   GET  /api/tags/values           -> { generation, time, tags: [value] }
 *   POST /api/config/tags           { tags: { "<id>": { field: value|null } | null } }
 *
 * descriptor: { id, label, type, count, address, registers, scale, offset, unit,
 *               access, staleMs, source, description, edited: [field] }
 * value:      { id, value, raw, quality: "good"|"stale"|"bad"|"waiting", code,
 *               reason, ageMs, time, errors }
 *   - value/raw are null until a first complete value was stored, arrays when
 *     count > 1; raw of a 64-bit integer is text (exact).
 *   - a bad or stale tag keeps its last good value: never show it without its
 *     quality.
 *
 * No demo fallback: an unreachable device is an error, not a value.
 */
import { api } from "./client.js";

export const getTags = () => api.get("/tags");
export const getTagValues = (prefix = "") =>
  api.get(`/tags/values${prefix ? `?prefix=${encodeURIComponent(prefix)}` : ""}`);

/** Save edits of one tag; a null field goes back to the reading's own setting. */
export const saveTagEdit = (id, fields) => api.post("/config/tags", { tags: { [id]: fields } });
/** Drop all edits of one tag. */
export const resetTag = (id) => api.post("/config/tags", { tags: { [id]: null } });
