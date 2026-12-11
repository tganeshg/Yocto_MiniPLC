#!/usr/bin/env python3
"""
Is the PLC cycle constant, whatever else the device does? (Docs/design/02-plc.md 4.4)

Runs a 10 ms cycle with a fixed piece of work at real-time priority on the Pi,
with the product running, while this PC and the Pi create load.

  run_jitter_test.py                 every load for 20 s, then all for 60 s
  run_jitter_test.py --minutes 10    all loads together only
  run_jitter_test.py --prio 0        same as a normal process (for comparison)
  run_jitter_test.py --runtime       the real plc-runtime with a large program instead of
                                     the probe; drives no outputs, needs --minutes or 1

Limits: start at most 1 ms late, no missed cycle, average cycle +/- 0.1 %,
work time within 0.5 ms of its median. Exit 1 if a limit is broken.

The Modbus and DLMS settings are replaced by unreachable devices during the test
and put back afterwards. In probe mode the real plc-runtime is stopped while the
probe runs (outputs off) and started again afterwards if it was running, in the
mode it had: the probe uses the same priority 80, so both would make each other
late and the PLC's own statistics would show it. Not covered: touching the screen.

Env: PI_IP (default 10.42.0.252), CC (cross compiler; else found in the build tree).
"""
import argparse
import glob
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

PI = os.environ.get("PI_IP", "10.42.0.252")
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
OPTS = ["-o", "UserKnownHostsFile=/tmp/known_hosts_pi", "-o", "StrictHostKeyChecking=no",
        "-o", "BatchMode=yes", "-o", "ConnectTimeout=10"]
CYCLE_US, WORK = 10000, 60000
DIR = "/tmp/jitter"
SERVICES = ("dlms-poller", "modbus-poller")
CONFIGS = ("dlms_master.json", "modbus_master.json")

DLMS_DEAD = {"connection": {"enabled": True, "ip": "10.42.0.99", "port": 4059,
                            "clientAddress": 16, "serverAddress": 1,
                            "authentication": "none", "pollMs": 500},
             "reads": [{"name": "E", "enabled": True, "obis": "1.0.1.8.0.255",
                        "objectType": "register", "attribute": 2, "dataType": "uint32",
                        "multiplier": 1, "unit": "Wh", "poolAddress": 6100}]}

# Loads made on the Pi itself. They stop when $DIR/stop appears.
PI_LOADS = {
    "cpu": "while [ ! -e {d}/stop ]; do i=0; while [ $i -lt 5000 ]; do i=$((i+1)); done; done",
    "sd": "while [ ! -e {d}/stop ]; do dd if=/dev/zero of=/home/root/jitter.tmp bs=64k count=100 "
          "conv=fsync 2>/dev/null; done; rm -f /home/root/jitter.tmp",
    "fork": "while [ ! -e {d}/stop ]; do /bin/ls -lR /etc >/dev/null; done",
}


def ssh(cmd, timeout=60, check=True):
    r = subprocess.run(["ssh", *OPTS, f"root@{PI}", cmd], capture_output=True, text=True, timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError(f"ssh failed: {cmd}\n{r.stderr}")
    return r.stdout


def build(path):
    tmp = os.path.join(ROOT, "build", "tmp", "work", "arm1176jzfshf-vfp-poky-linux-gnueabi")
    cc = os.environ.get("CC")
    if cc:
        cmd = cc.split()
    else:
        for comp in sorted(glob.glob(f"{tmp}/*/*/recipe-sysroot-native/usr/bin/arm-poky-linux-gnueabi/"
                                     "arm-poky-linux-gnueabi-gcc")):
            root = comp.split("/recipe-sysroot-native/")[0] + "/recipe-sysroot"
            if os.path.exists(root + "/usr/include/stdio.h") and os.path.exists(root + "/usr/lib/libc.so"):
                break
        else:
            sys.exit("no cross compiler found: bitbake any recipe first, or set CC")
        cmd = [comp, f"--sysroot={root}", "-mcpu=arm1176jzf-s", "-mfpu=vfp", "-mfloat-abi=hard", "-marm"]
    subprocess.run([*cmd, "-O2", "-Wall", "-Wextra", "-o", path, os.path.join(HERE, "jitter_probe.c")],
                   check=True)


class Load:
    """Background load; stop() ends it."""

    def __init__(self, names):
        self.stop_flag = threading.Event()
        self.threads, self.procs = [], []
        ssh(f"rm -f {DIR}/stop")
        for name in names:
            if name in PI_LOADS:
                body = PI_LOADS[name].format(d=DIR)
                self.procs.append(subprocess.Popen(["ssh", *OPTS, f"root@{PI}", body],
                                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
            elif name == "web":
                for _ in range(4):
                    self.spawn(self.fetch, ASSETS)
            elif name == "rest":
                for _ in range(3):
                    self.spawn(self.fetch, ["/api/tags", "/api/tags/values", "/api/regs?start=0&count=100"])
            elif name == "ping":
                self.procs.append(subprocess.Popen(["ping", "-q", "-i", "0.002", "-s", "1400", PI],
                                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        time.sleep(1)

    def spawn(self, fn, *a):
        t = threading.Thread(target=fn, args=a, daemon=True)
        t.start()
        self.threads.append(t)

    def fetch(self, paths):
        while not self.stop_flag.is_set():
            for p in paths:
                try:
                    urllib.request.urlopen(f"http://{PI}{p}", timeout=15).read()
                except OSError:
                    time.sleep(0.2)

    def stop(self):
        self.stop_flag.set()
        ssh(f"touch {DIR}/stop", timeout=90)
        for p in self.procs:
            if p.args[0] == "ping":
                p.terminate()
            try:
                p.wait(30)
            except subprocess.TimeoutExpired:
                p.kill()
        for t in self.threads:
            t.join(20)


def run(name, loads, seconds, prio):
    load = Load(loads)
    try:
        out = ssh(f"{DIR}/jitter_probe {CYCLE_US} {seconds} {prio} {WORK}", timeout=seconds + 120)
    finally:
        load.stop()
    r = json.loads(out)
    spread = r["exec"]["max"] - r["exec"]["median"]
    avg_err = abs(r["avg_cycle_us"] - CYCLE_US) / CYCLE_US * 100
    ok = r["late"]["max"] <= 1000 and r["missed"] == 0 and avg_err <= 0.1 and spread <= 500
    print(f"  {'PASS' if ok else 'FAIL'}  {name:9} late median {r['late']['median']:>5} p99.9 {r['late']['p999']:>6} "
          f"max {r['late']['max']:>6} us | missed {r['missed']:>3} | over 1 ms {r['over1ms']:>4} of {r['cycles']} | "
          f"work {r['exec']['median']} +{spread} us | cycle {r['avg_cycle_us']:.1f} us", flush=True)
    return ok


def call(path, body=None):
    req = urllib.request.Request(f"http://{PI}/api{path}", data=None if body is None else json.dumps(body).encode(),
                                 method="GET" if body is None else "POST", headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=90) as r:
        t = r.read().decode()
        return json.loads(t) if t else None


def run_runtime(loads, seconds):
    """A project of about 4000 instructions, half of it in every scan-relevant feature."""
    src = "".join(f"a[{i % 50}] := a[{(i * 7) % 50}] + {i};\nr := r * 1.0001 + {i}.5;\n" for i in range(380))
    src += "FOR i := 0 TO 49 DO s := s + a[i]; END_FOR;\nt(IN := NOT t.Q, PT := T#1s);\ntemp := sys.cpu_temp;\nn := n + 1;\n"
    p = {"cycleMs": CYCLE_US // 1000, "globals": [{"name": "temp", "type": "REAL"}, {"name": "n", "type": "DINT"}], "blocks": [], "tests": [],
         "inputs": {}, "outputs": {"hold": [False] * 4}, "programs": [{"name": "Load_ST", "lang": "ST", "every": 1, "source": src, "vars": [
             {"name": "a", "type": "DINT[50]"}, {"name": "r", "type": "LREAL"}, {"name": "s", "type": "DINT"}, {"name": "i", "type": "INT"}, {"name": "t", "type": "TON"}]}]}
    ssh(f"rm -rf {DIR}/plc; cp -a /etc/plc/plc {DIR}/plc 2>/dev/null; true")
    load = None
    try:
        rev = call("/plc/project", {"rev": call("/plc/project")["rev"], "project": p})["rev"]
        r = call("/plc/apply", {"rev": rev})
        if not r.get("applied"):
            sys.exit(f"cannot apply the test program: {r['diags'][:3]}")
        call("/plc/run", {})
        time.sleep(2)
        call("/plc/clearstats", {})
        load = Load(loads)
        time.sleep(seconds)
        st = None
        for _ in range(10):
            try:
                st = call("/plc/status")
                break
            except OSError:
                time.sleep(1)
    finally:
        if load:
            load.stop()
        ssh(f"/etc/init.d/plc-runtime stop >/dev/null 2>&1; rm -rf /etc/plc/plc; [ -d {DIR}/plc ] && cp -a {DIR}/plc /etc/plc/plc; "
            "/etc/init.d/plc-firmware restart >/dev/null 2>&1; sleep 2; /etc/init.d/plc-runtime start >/dev/null 2>&1", timeout=120)
    ok = st["lateMaxUs"] <= 1000 and st["missed"] == 0 and st["state"] == "run" and st["scanMaxUs"] <= st["scanAvgUs"] + 500
    print(f"  {'PASS' if ok else 'FAIL'}  plc-runtime, {r['stats']['instructions']} instructions (estimate {r['stats']['estimateUs']} us): {st['cycles']} cycles | late max "
          f"{st['lateMaxUs']} us | missed {st['missed']} | scan average {st['scanAvgUs']} us, max {st['scanMaxUs']} us | starts by lateness "
          f"(<100 <200 <300 <500 us <1 <2 <5 ms more): {st['lateHist']}", flush=True)
    return ok


def main():
    global ASSETS
    ap = argparse.ArgumentParser()
    ap.add_argument("--minutes", type=float, help="all loads together only, for this long")
    ap.add_argument("--seconds", type=int, default=20, help="per load (default 20)")
    ap.add_argument("--prio", type=int, default=80)
    ap.add_argument("--runtime", action="store_true", help="the real plc-runtime")
    ap.add_argument("--only", help="comma separated loads: none,cpu,sd,fork,web,rest,ping,all")
    a = ap.parse_args()

    html = urllib.request.urlopen(f"http://{PI}/", timeout=15).read().decode()
    ASSETS = ["/"] + [p.split('"')[0] for p in html.split('"')[1:] if p.startswith("/assets/")]

    with tempfile.TemporaryDirectory() as tmp:
        build(tmp + "/jitter_probe")
        ssh(f"mkdir -p {DIR}")
        subprocess.run(["scp", "-q", *OPTS, tmp + "/jitter_probe", f"root@{PI}:{DIR}/"], check=True)
    print(f"== cycle {CYCLE_US} us, priority {a.prio}, {PI}: {ssh('uname -r -v').strip()}", flush=True)

    ssh("; ".join(f"[ -e /etc/plc/{c} ] && cp -p /etc/plc/{c} {DIR}/{c}" for c in CONFIGS) + "; true")
    ok = True
    plc_was_running = False
    try:
        if not a.runtime:
            # The probe and the PLC scan would share priority 80 and delay each other.
            plc_was_running = ssh("pidof plc-runtime >/dev/null && echo yes || echo no").strip() == "yes"
            if plc_was_running:
                ssh("/etc/init.d/plc-runtime stop >/dev/null 2>&1", timeout=60)
                print("(stopped plc-runtime for the probe runs; outputs are off until the end)", flush=True)
        req = urllib.request.Request(f"http://{PI}/api/config/dlms/master", method="POST",
                                     data=json.dumps(DLMS_DEAD).encode(),
                                     headers={"Content-Type": "application/json"})
        urllib.request.urlopen(req, timeout=30)
        modbus = json.load(urllib.request.urlopen(f"http://{PI}/api/config/modbus/master", timeout=15))
        modbus["connection"].update(enabled=True, ip="10.42.0.99")
        req = urllib.request.Request(f"http://{PI}/api/config/modbus/master", method="POST",
                                     data=json.dumps(modbus).encode(),
                                     headers={"Content-Type": "application/json"})
        urllib.request.urlopen(req, timeout=30)
        time.sleep(3)

        every = ["cpu", "sd", "fork", "web", "rest", "ping"]
        if a.runtime:
            ok &= run_runtime(every, int((a.minutes or 1) * 60))
        elif a.minutes:
            ok &= run("all", every, int(a.minutes * 60), a.prio)
        else:
            names = a.only.split(",") if a.only else ["none", *every, "all"]
            for n in names:
                loads = [] if n == "none" else every if n == "all" else [n]
                ok &= run(n, loads, a.seconds * (3 if n == "all" else 1), a.prio)
    finally:
        back = "; ".join(f"if [ -e {DIR}/{c} ]; then cp -p {DIR}/{c} /etc/plc/{c}; else rm -f /etc/plc/{c}; fi"
                         for c in CONFIGS)
        ssh(f"touch {DIR}/stop; {back}; " + "; ".join(f"/etc/init.d/{s} restart >/dev/null 2>&1" for s in SERVICES)
            + f"; sleep 2; rm -rf {DIR}", timeout=120)
        print("(restored the Modbus and DLMS settings)")
        if plc_was_running:
            ssh("/etc/init.d/plc-runtime start >/dev/null 2>&1", timeout=60)
            print("(started plc-runtime again, in its saved mode)")
    print("ALL PASS" if ok else "FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
