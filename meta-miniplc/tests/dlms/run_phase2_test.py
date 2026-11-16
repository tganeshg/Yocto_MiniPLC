#!/usr/bin/env python3
"""
End-to-end Phase 2 test: the dlms-poller process (DLMS/COSEM master), on the Pi.

Flow (mirrors the Modbus test):
  1. Start dlms_sim.py on the host (DLMS/TCP, port 4059, server address 1).
  2. Over SSH: back up /etc/plc/dlms_master.json, write a test config
     pointing at HOST_IP:4059 (public client 16, no authentication).
  3. Restart /etc/init.d/dlms-poller (it loads the config on start).
  4. Poll /var/log/dlms-poller.log for the connect line, the meter id and one
     `[DLMS] read ...` line per register with the seeded raw value.
  5. Tear down: stop the sim, restore (or remove) the config, restart the poller.

Pass criteria are the exact log lines from dlms_seed.py -- they are what
dlms_master.c prints (once per association).  The same C code is verified
natively, without a Pi, by run_host_test.sh; this test adds the real target:
ARM build, packaging, init script, config file and network path.

Passed on the Pi (RPi B+, 2026-11-15) against dlms_sim.py.

Host deps: gurux-dlms (for dlms_sim.py).  If it is not installed
system-wide, export PYTHONPATH to an unpacked wheel; the simulator inherits it.
"""
import json
import os
import signal
import subprocess
import sys
import time
from pathlib import Path

import dlms_seed as seed

HOST_IP   = os.environ.get("HOST_IP",   "10.42.0.1")
PI_IP     = os.environ.get("PI_IP",     "10.42.0.252")
SIM_PORT  = int(os.environ.get("SIM_PORT", str(seed.PORT_DEFAULT)))
SSH_OPTS  = ["-o", "UserKnownHostsFile=/tmp/known_hosts_pi",
             "-o", "StrictHostKeyChecking=no"]

EXPECT_CONNECT = seed.CONNECT_LINE_FMT.format(
    host=HOST_IP, port=SIM_PORT, client=seed.CLIENT_PUBLIC,
    server=seed.SERVER_ADDRESS)
EXPECT_LINES = [seed.METER_ID_LINE] + seed.READ_LINES
BACKUP = "/tmp/dlms_master.json.test-backup"


def ssh(cmd: str, check: bool = True) -> str:
    full = ["ssh"] + SSH_OPTS + [f"root@{PI_IP}", cmd]
    r = subprocess.run(full, capture_output=True, text=True, timeout=20)
    if check and r.returncode != 0:
        print(f"[ssh FAIL] cmd={cmd!r}\n  stdout={r.stdout!r}\n  stderr={r.stderr!r}",
              file=sys.stderr)
        raise RuntimeError(f"ssh failed: {cmd}")
    return r.stdout


def header(msg: str) -> None:
    print(f"\n=== {msg} " + "=" * max(4, 60 - len(msg)), flush=True)


def start_sim() -> subprocess.Popen:
    sim = Path(__file__).parent / "dlms_sim.py"
    proc = subprocess.Popen(
        [sys.executable, str(sim), "--port", str(SIM_PORT)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        preexec_fn=os.setsid,
        cwd=str(sim.parent),
    )
    deadline = time.time() + 5
    while time.time() < deadline:
        line = proc.stdout.readline()
        if not line:
            if proc.poll() is not None:
                break
            time.sleep(0.1)
            continue
        print("  sim>", line.rstrip(), flush=True)
        if "listening" in line:
            return proc
    raise RuntimeError("simulator failed to come up (is gurux-dlms importable?)")


def stop_sim(proc: subprocess.Popen) -> None:
    try:
        os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
        proc.wait(timeout=3)
    except Exception:
        try:
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
        except Exception:
            pass


def write_pi_config() -> None:
    cfg = json.dumps(seed.master_config(HOST_IP, SIM_PORT), indent=2)
    cmd = (f"mkdir -p /etc/plc ; "
           f"if [ -f {seed.CONFIG_PATH} ]; then cp {seed.CONFIG_PATH} {BACKUP}; "
           f"else rm -f {BACKUP}; fi ; "
           f"cat > {seed.CONFIG_PATH} <<'EOF'\n{cfg}\nEOF\n"
           f"cat {seed.CONFIG_PATH}")
    print(ssh(cmd).rstrip())


def restart_poller() -> None:
    # The init script truncates /var/log/dlms-poller.log on start.
    ssh("/etc/init.d/dlms-poller restart", check=False)


def log_ok(log: str) -> bool:
    return EXPECT_CONNECT in log and all(line in log for line in EXPECT_LINES)


def tail_log(seconds: int) -> str:
    deadline = time.time() + seconds
    last = ""
    while time.time() < deadline:
        try:
            last = ssh("cat /var/log/dlms-poller.log 2>/dev/null || true",
                       check=False)
        except Exception as e:
            print(f"  (ssh poll error: {e})", flush=True)
            time.sleep(1)
            continue
        if log_ok(last):
            return last
        time.sleep(1)
    return last


def cleanup() -> None:
    ssh("/etc/init.d/dlms-poller stop ; "
        f"if [ -f {BACKUP} ]; then mv {BACKUP} {seed.CONFIG_PATH}; "
        f"else rm -f {seed.CONFIG_PATH}; fi ; "
        "/etc/init.d/dlms-poller start", check=False)


def main() -> int:
    header(f"Phase 2 test  HOST={HOST_IP}  PI={PI_IP}  PORT={SIM_PORT}")

    sim = None
    try:
        header("Start DLMS simulator on host")
        sim = start_sim()

        header("Write DLMS config on Pi")
        write_pi_config()

        header("Restart dlms-poller (it auto-connects on startup)")
        restart_poller()

        header("Watch /var/log/dlms-poller.log on Pi (up to 30s)")
        log = tail_log(30)
        print(log.rstrip())

        header("Verdict")
        ok_conn = EXPECT_CONNECT in log
        print(f"  {'PASS' if ok_conn else 'FAIL'}  {EXPECT_CONNECT}")
        ok_all = ok_conn
        for line in EXPECT_LINES:
            ok = line in log
            ok_all &= ok
            print(f"  {'PASS' if ok else 'FAIL'}  {line}")
        return 0 if ok_all else 1
    finally:
        if sim is not None:
            header("Stop simulator")
            stop_sim(sim)
        header("Cleanup Pi (restore DLMS config, fresh log)")
        cleanup()


if __name__ == "__main__":
    sys.exit(main())
