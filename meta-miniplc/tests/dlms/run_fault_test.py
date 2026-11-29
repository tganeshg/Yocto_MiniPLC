#!/usr/bin/env python3
"""
Fault test on the Pi: what the status says, and what keeps running, when the
meter or the dlms-poller process fails.

  hang    SIGSTOP the worker       -> status goes disconnected, then recovers
  crash   SIGSEGV the worker       -> disconnected, supervisor restarts it
  meter   kill the simulated meter -> disconnected while the poller runs on
  stop    init.d stop / start      -> "poller not running" straight away
  orphan  SIGKILL the supervisor   -> the worker goes too
The HMI and firmware must keep the same pid throughout.

Starts its own simulator; restores the Pi's DLMS config afterwards.
Env: PI_IP, HOST_IP, SIM_PORT (see run_phase2_test.py).
"""
import json
import os
import sys
import time
import urllib.request

os.environ.setdefault("SIM_PORT", "4060")
import run_phase2_test as p2   # noqa: E402

fails = 0


def check(name, ok, detail=""):
    global fails
    fails += 0 if ok else 1
    print(f"  {'PASS' if ok else 'FAIL'}  {name}" + (f"   [{detail}]" if detail != "" else ""), flush=True)


def status():
    with urllib.request.urlopen(f"http://{p2.PI_IP}/api/config/dlms/master/status", timeout=10) as r:
        return json.load(r)


def wait(cond, limit):
    """Seconds until cond(status) is true, or None after `limit`."""
    t0 = time.time()
    while time.time() - t0 < limit:
        if cond(status()):
            return round(time.time() - t0, 1)
        time.sleep(0.5)
    return None


def ssh(cmd):
    return p2.ssh(cmd, check=False).strip()


def pids():
    """(supervisor, worker) of the poller; None where not running."""
    sup = ssh("cat /run/dlms-poller.pid 2>/dev/null")
    allp = ssh("pidof dlms-poller").split()
    return (sup if sup in allp else None,
            next((p for p in allp if p != sup), None))


def write_enabled(on):
    """Rewrite the test config in place (the backup is already taken)."""
    cfg = p2.seed.master_config(p2.HOST_IP, p2.SIM_PORT)
    cfg["connection"]["enabled"] = on
    p2.ssh(f"cat > {p2.seed.CONFIG_PATH} <<'EOF'\n{json.dumps(cfg)}\nEOF\n")


up = lambda s: s["connected"] and s["pollerRunning"]           # noqa: E731
dead = lambda s: not s["connected"] and not s["pollerRunning"]  # noqa: E731


def main():
    print(f"== fault test  PI={p2.PI_IP}  HOST={p2.HOST_IP}:{p2.SIM_PORT}")
    sim = None
    try:
        sim = p2.start_sim()
        p2.write_pi_config()
        p2.restart_poller()
        others = ssh("pidof miniplc-hmi; pidof plc_firmware")
        check("starts connected", wait(up, 30) is not None)
        sup, worker = pids()
        check("supervisor and worker running", sup and worker, f"{sup}/{worker}")

        print("\n-- hang (SIGSTOP worker)")
        ssh(f"kill -STOP {worker}")
        t = wait(dead, 25)
        check("status: disconnected, poller not running", t is not None, f"{t} s")
        ssh(f"kill -CONT {worker}")
        t = wait(up, 30)
        check("recovers when it resumes", t is not None, f"{t} s")

        print("\n-- crash (SIGSEGV worker)")
        t0 = time.time()
        ssh(f"kill -SEGV {pids()[1]}")
        n0 = status()["successCount"]
        t = wait(lambda s: up(s) and pids()[1] not in (None, worker), 40)
        check("supervisor restarted it and it reconnected", t is not None, f"{round(time.time() - t0, 1)} s")
        check("same supervisor, new worker", pids()[0] == sup and pids()[1] != worker, pids())
        n1 = status()["successCount"]
        time.sleep(3)
        check("reads are advancing", status()["successCount"] > n1, f"before crash {n0}")

        print("\n-- crash while the meter is also gone (nothing can mask it)")
        p2.stop_sim(sim)
        sim = None
        t = wait(lambda s: not s["connected"] and s["pollerRunning"], 25)
        check("meter gone: disconnected, poller still running", t is not None, f"{t} s")
        ssh(f"kill -SEGV {pids()[1]}")
        time.sleep(1)
        check("not shown connected after the crash", not status()["connected"])
        sim = p2.start_sim()
        t = wait(up, 60)
        check("reconnects when the meter returns", t is not None, f"{t} s")

        print("\n-- stop / start")
        ssh("/etc/init.d/dlms-poller stop")
        check("no process left", pids() == (None, None), pids())
        check("status: poller not running", dead(status()), status())
        # "enabled" must follow the saved config, not the dead poller's old flag.
        check("enabled from config: true", status()["enabled"] is True)
        write_enabled(False)
        check("enabled from config: false", status()["enabled"] is False)
        write_enabled(True)
        ssh("/etc/init.d/dlms-poller start >/dev/null 2>&1 </dev/null")
        t = wait(up, 30)
        check("starts again", t is not None, f"{t} s")

        print("\n-- orphan (SIGKILL supervisor)")
        ssh(f"kill -KILL {pids()[0]}")
        time.sleep(4)
        check("worker exits with it", ssh("pidof dlms-poller") == "")
        check("status: poller not running", dead(status()))

        print("\n-- the rest of the system")
        check("HMI and firmware kept running (same pids)",
              ssh("pidof miniplc-hmi; pidof plc_firmware") == others and others != "", others.split())
    finally:
        if sim is not None:
            p2.stop_sim(sim)
        p2.cleanup()
    print(f"\n{'ALL PASS' if fails == 0 else str(fails) + ' FAILED'}")
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
