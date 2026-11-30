import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { errorText, getOnline, sim } from "../api/plc.js";
import { isFloat, valueMap } from "../domain/plc/names.js";

/*
 * usePlcLive --- values of the running or simulated program for one unit, about 5 times
 * a second: live(name) -> { v, type } or null, probe(elementId) -> power after it.
 */
export function usePlcLive(mode, report, unitName, sid, extra) {
  const [snap, setSnap] = useState(null);               // { vals: Map, info, t }
  const [error, setError] = useState(null);
  const map = useMemo(() => valueMap(report, unitName), [report, unitName]);
  const probes = useMemo(() => report?.probes?.[unitName] || {}, [report, unitName]);

  const want = useMemo(() => {
    const i = new Set(), f = new Set();
    const put = ({ cell, type }) => (isFloat(type) ? f : i).add(cell);
    Object.values(probes).forEach((c) => i.add(c));
    for (const n of extra || []) if (map.has(n.toLowerCase())) put(map.get(n.toLowerCase()));
    for (const x of map.values()) { if (i.size + f.size >= 590) break; put(x); }
    return { i: [...i], f: [...f] };
  }, [map, probes, extra]);

  const busy = useRef(false);
  const ask = useCallback(async (body) => {
    const r = mode === "online" ? await getOnline(report.hash, want.i, want.f) : await sim({ sid, ...body, i: want.i, f: want.f });
    const vals = new Map();
    want.i.forEach((c, k) => vals.set(c, r.i?.[k]));
    want.f.forEach((c, k) => vals.set(c, r.f?.[k]));
    setSnap({ vals, info: r, t: Date.now() });
    setError(null);
    return r;
  }, [mode, report, want, sid]);

  useEffect(() => {
    setSnap(null);
    setError(null);
    if (mode === "edit" || !report) return undefined;
    let alive = true;
    const tick = async () => {
      if (busy.current) return;
      busy.current = true;
      try { if (alive) await ask({ cmd: "get" }); } catch (e) { if (alive) setError({ text: errorText(e), status: e?.status }); }
      busy.current = false;
    };
    tick();
    const id = setInterval(tick, 200);
    return () => { alive = false; clearInterval(id); };
  }, [mode, report, ask]);

  const live = useMemo(() => {
    if (!snap) return null;
    return (name) => { const x = map.get(name); return x ? { v: snap.vals.get(x.cell), type: x.type } : null; };
  }, [snap, map]);
  const probe = useMemo(() => {
    if (!snap) return null;
    return (id) => (probes[id] == null ? false : !!snap.vals.get(probes[id]));
  }, [snap, probes]);
  return { live, probe, info: snap?.info, stamp: snap?.t, error, ask, names: map };
}
