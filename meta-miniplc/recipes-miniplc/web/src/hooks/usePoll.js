import { useEffect, useState, useCallback } from "react";

/*
 * usePoll --- generic polling hook.
 * Calls `fn` immediately and then every `intervalMs`. Cleans up on unmount
 * and skips overlapping calls. Framework glue only --- no domain logic.
 *
 * "In flight" belongs to one run of the effect: a call still running from a run that
 * was cleaned up (deps changed, or React's development double mount) must not stop
 * the new run's first call, or the page waits a whole interval for data.
 */
export function usePoll(fn, intervalMs = 2000, deps = []) {
  const [data, setData] = useState(null);
  const [error, setError] = useState(null);
  const [loading, setLoading] = useState(true);
  // eslint-disable-next-line react-hooks/exhaustive-deps
  const runner = useCallback(fn, deps);

  useEffect(() => {
    let alive = true;
    let inFlight = false;
    const tick = async () => {
      if (inFlight) return;
      inFlight = true;
      try {
        const result = await runner();
        if (alive) {
          setData(result);
          setError(null);
        }
      } catch (e) {
        if (alive) setError(e);
      } finally {
        inFlight = false;
        if (alive) setLoading(false);
      }
    };
    tick();
    const id = setInterval(tick, intervalMs);
    return () => {
      alive = false;
      clearInterval(id);
    };
  }, [runner, intervalMs]);

  return { data, error, loading };
}
