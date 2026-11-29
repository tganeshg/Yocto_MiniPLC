import { useRef } from "react";
import { getTags, getTagValues } from "../api/tags.js";
import { usePoll } from "./usePoll.js";

/*
 * useTags --- live tags: descriptor and value merged. Values are polled; the
 * descriptors are only fetched again when the table changed (generation).
 * Returns { tags, error, loading }; tags is null until the first answer, and after
 * a failure, so that old values are never mistaken for live ones.
 */
export function useTags(intervalMs = 1000) {
  const table = useRef({ generation: null, byId: {} });
  const { data, error, loading } = usePoll(async () => {
    let v;
    try {
      v = await getTagValues();
    } catch (e) {
      table.current.generation = null;    // it may have rebooted: start over
      throw e;
    }
    if (v.generation !== table.current.generation) {
      const d = await getTags();
      table.current = { generation: d.generation, byId: Object.fromEntries(d.tags.map((t) => [t.id, t])) };
    }
    return v.tags.filter((t) => table.current.byId[t.id]).map((t) => ({ ...table.current.byId[t.id], ...t }));
  }, intervalMs);
  return { tags: error ? null : data, error, loading };
}
