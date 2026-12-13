#!/usr/bin/env python3
"""About on the Pi: GET /api/system/about against what the device says over SSH.
Read only, changes nothing. Env: PI_IP (default 10.42.0.252)."""
import json
import os
import subprocess
import sys
import urllib.request

PI = os.environ.get("PI_IP", "10.42.0.252")
SSH = ["ssh", "-o", "UserKnownHostsFile=/tmp/known_hosts_pi", "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes", f"root@{PI}"]
bad = 0


def check(c, what, d=""):
    global bad
    print(("  ok   " if c else "  FAIL ") + what + ("" if c else f" {str(d)[:400]}"))
    bad += not c


def ssh(cmd):
    return subprocess.run(SSH + [cmd], capture_output=True, text=True, timeout=30).stdout


def get(path):
    return json.load(urllib.request.urlopen(f"http://{PI}/api{path}", timeout=10))


a = get("/system/about")
rel = dict(l.split("=", 1) for l in ssh("cat /etc/flexidon-release").split("\n") if "=" in l)
rel = {k: v.strip('"') for k, v in rel.items()}
print(f"== {a['product']} {a['version']} on {PI}")
check(a["release"] and a["version"] == rel.get("VERSION") and a["commit"] == rel.get("COMMIT") and a["buildTime"] == rel.get("BUILD_TIME"),
      "version, commit, build time as in /etc/flexidon-release", (a, rel))
check(len(a["parts"]) == 8 and a["partsDiffer"] == 0, f"8 parts, all as built ({a['partsDiffer']} differ)", [p for p in a["parts"] if p["differs"]])
for p in a["parts"]:
    if p["id"] in ("mini-plc-web", "libmdcu-pool"):
        check(p["running"] is None, f"{p['id']}: not a service")
    else:
        check(p["running"] is True, f"{p['id']} {p['build']}: running", p)
check(a["kernel"] == ssh("uname -r").strip() and a["realtime"], f"kernel {a['kernel']}, real-time")
check(a["model"] == ssh("cat /proc/device-tree/model").strip("\x00\n"), f"model {a['model']}")
check(a["serial"] and a["serial"] in ssh("grep Serial /proc/cpuinfo") and a["mac"] == ssh("cat /sys/class/net/eth0/address").strip(), "serial and MAC")
check(bool(a["os"]), f"OS: {a['os']}")
check(get("/system/version")["firmware"] == a["version"], "/api/system/version says the same")
print(f"about pi: {'ALL PASS' if not bad else 'FAILED'}")
sys.exit(1 if bad else 0)
