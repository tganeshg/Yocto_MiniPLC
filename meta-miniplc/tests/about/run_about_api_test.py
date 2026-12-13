#!/usr/bin/env python3
"""About on the Pi: GET /api/system/about, /diagnostics and /licenses against what the
device says over SSH.
Read only, changes nothing. Env: PI_IP (default 10.42.0.252)."""
import json
import os
import subprocess
import sys
import urllib.error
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
d = get("/system/diagnostics")
rel = dict(l.split("=", 1) for l in ssh("cat /etc/flexidon-release").split("\n") if "=" in l)
rel = {k: v.strip('"') for k, v in rel.items()}
dev = dict(l.split("=", 1) for l in ssh("cat /etc/flexidon-device").split("\n") if "=" in l and not l.startswith("#"))
dev = {k: v.strip('"') for k, v in dev.items()}
print(f"== {a['product']} {a['version']} on {PI}")

print("-- About (customers)")
check(a["product"] == dev["MODEL_NAME"] and a["model"] == dev["MODEL"] and a["supportEmail"] == dev["SUPPORT_EMAIL"],
      "product, model, support from /etc/flexidon-device", (a, dev))
check(a["version"] == rel.get("VERSION") and a["releaseDate"] == rel.get("BUILD_TIME", "")[:10], "version and release date as in /etc/flexidon-release")
bs = ssh("sed -n 's/^Serial[[:space:]]*: //p' /proc/cpuinfo").strip()
check(a["serial"] == (dev.get("SERIAL") or f"{dev['SERIAL_PREFIX']}-{bs[-8:].upper()}"), f"serial {a['serial']}")
check(a["ip"] == PI and a["mac"] == ssh("cat /sys/class/net/eth0/address").strip().upper(), f"network {a['ip']}, {a['mac']}")
deep = {"kernel", "commit", "parts", "buildTime", "board", "boardSerial", "os", "hostname"}
check(not deep & set(a), "nothing technical", deep & set(a))

print("-- Diagnostics (service)")
check(d["release"] and d["commit"] == rel.get("COMMIT") and d["buildTime"] == rel.get("BUILD_TIME"), "commit and build time as in the release file", (d, rel))
check(len(d["parts"]) == 9 and d["partsDiffer"] == 0, f"9 parts, all as built ({d['partsDiffer']} differ)", [p for p in d["parts"] if p["differs"]])
for p in d["parts"]:
    if p["id"] in ("mini-plc-web", "libmdcu-pool"):
        check(p["running"] is None, f"{p['id']}: not a service")
    else:
        check(p["running"] is True, f"{p['id']} {p['build']}: running", p)
check(d["kernel"] == ssh("uname -r").strip() and d["realtime"], f"kernel {d['kernel']}, real-time")
check(d["board"] == ssh("cat /proc/device-tree/model").strip("\x00\n") and d["boardSerial"] == bs, f"board {d['board']}")
check(bool(d["os"]), f"OS: {d['os']}")

print("-- Licenses")
l = get("/system/licenses")
names = {c["name"] for c in l["components"]}
n_man = len(set(ssh("sed -n 's/^RECIPE NAME: //p' /usr/share/flexidon/licenses/license.manifest").split()))
check(len(names) == n_man and n_man > 50, f"{len(names)} components, as in the manifest")
check({"linux-raspberrypi", "busybox", "gurux-dlms", "libmodbus", "mosquitto", "lvgl", "civetweb"} <= names, "kernel, BusyBox, Gurux, libmodbus, Mosquitto, LVGL, civetweb listed",
      {"linux-raspberrypi", "busybox", "gurux-dlms", "libmodbus", "mosquitto", "lvgl", "civetweb"} - names)
check(l["sourceOfferEmail"] == dev["SOURCE_OFFER_EMAIL"], "source-code offer address")
t = urllib.request.urlopen(f"http://{PI}/api/system/licenses?name=gurux-dlms&file=generic_GPL-2.0-only", timeout=10).read().decode()
check("GNU GENERAL PUBLIC LICENSE" in t, "Gurux's GPL text through nginx")
try:
    urllib.request.urlopen(f"http://{PI}/api/system/licenses?name=..&file=etc%2Fshadow", timeout=10)
    check(False, "a path outside the folder is refused")
except urllib.error.HTTPError as e:
    check(e.code == 404, "a path outside the folder is refused", e.code)
check(get("/system/version")["firmware"] == a["version"], "/api/system/version says the same")
print(f"about pi: {'ALL PASS' if not bad else 'FAILED'}")
sys.exit(1 if bad else 0)
