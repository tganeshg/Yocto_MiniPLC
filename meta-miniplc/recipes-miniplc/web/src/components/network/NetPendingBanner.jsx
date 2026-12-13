import { useEffect, useState } from "react";
import { usePoll } from "../../hooks/usePoll.js";
import { getNetConfig, keepNet, undoNet } from "../../api/netcfg.js";
import { mmss, NET_CHANGED } from "../../domain/network.js";

/*
 * On every page while a network change from the web waits to be kept: Keep or Undo, and
 * the time left before the device goes back by itself. Shown on all pages because after
 * an address change the user lands on the new address's start page.
 * LIVE: GET /api/config/network every 5 s, counted down in between.
 */
export default function NetPendingBanner() {
  const { data } = usePoll(getNetConfig, 5000);
  const [left, setLeft] = useState(null);
  const [busy, setBusy] = useState(false);
  const [msg, setMsg] = useState("");
  useEffect(() => { setLeft(data?.pendingSeconds ?? null); }, [data]);
  useEffect(() => {
    if (left == null || left <= 0) return undefined;
    const t = setTimeout(() => setLeft((s) => (s == null ? s : s - 1)), 1000);
    return () => clearTimeout(t);
  }, [left]);
  if (left == null && !msg) return null;
  async function act(fn, done) {
    setBusy(true);
    try {
      await fn();
      setLeft(null);
      setMsg(done);
      setTimeout(() => setMsg(""), 4000);
      window.dispatchEvent(new Event(NET_CHANGED));       // the Network tab reloads
    }
    catch (e) { setMsg(e.message); }
    finally { setBusy(false); }
  }
  if (left == null) return <div className="alert alert-success py-2 small mb-3" role="status">{msg}</div>;
  return (
    <div className="alert alert-warning d-flex flex-wrap align-items-center gap-2 py-2 mb-3" role="alert">
      <div className="flex-grow-1 small">
        <strong>New network settings.</strong> Keep them? Otherwise the device goes back to the
        previous settings in <span className="font-monospace">{mmss(left)}</span>.
        {msg && <span className="text-danger ms-2">{msg}</span>}
      </div>
      <button type="button" className="btn btn-success btn-sm" disabled={busy} onClick={() => act(keepNet, "Network settings kept.")}>Keep</button>
      <button type="button" className="btn btn-outline-secondary btn-sm" disabled={busy} onClick={() => act(undoNet, "Previous network settings are back.")}>Undo</button>
    </div>
  );
}
