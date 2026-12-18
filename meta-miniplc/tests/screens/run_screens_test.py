#!/usr/bin/env python3
"""
Screens on the Pi, end to end (design 05 step 8): a small PLC program, pages saved
over REST through nginx, the display reads them, and PLC variables set the way the
display sets them ("set plc.x v" on /run/plc-runtime.sock), with refusals.

No output is driven: the test program only computes. The device's PLC files, its
pages and the run state are put back afterwards.
Env: PI_IP (default 10.42.0.252).
"""
import json
import os
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request

PI = os.environ.get("PI_IP", "10.42.0.252")
SSH = ["ssh", "-o", "UserKnownHostsFile=/tmp/known_hosts_pi", "-o", "StrictHostKeyChecking=yes", "-o", "BatchMode=yes", f"root@{PI}"]
fails = total = 0

# what the display's plc_ctl does: one line to the runtime, one line back
SEND = """
import socket, sys
s = socket.socket(socket.AF_UNIX)
s.settimeout(5)
s.connect("/run/plc-runtime.sock")
s.send((" ".join(sys.argv[1:]) + "\\n").encode())
print(s.recv(300).decode().strip())
"""


def check(name, ok, detail=""):
    global fails, total
    total += 1
    fails += 0 if ok else 1
    print(f"  {'ok  ' if ok else 'FAIL'} {name}" + ("" if ok else f"   [{detail}]"))


def ssh(c, timeout=60, stdin=None):
    return subprocess.run(SSH + [c] if isinstance(c, str) else SSH + c, capture_output=True, text=True, timeout=timeout, input=stdin).stdout


def plc(cmd):
    return ssh(["python3", "-", *cmd.split()], stdin=SEND).strip()


def call(method, path, body=None, raw=None):
    data = raw if raw is not None else json.dumps(body).encode() if body is not None else None
    hdr = {"Content-Type": "application/octet-stream" if raw is not None else "application/json"} if data is not None else {}
    req = urllib.request.Request(f"http://{PI}/api{path}", data=data, method=method, headers=hdr)
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            t = r.read().decode()
            return r.status, json.loads(t) if t else None
    except urllib.error.HTTPError as e:
        t = e.read().decode()
        try:
            return e.code, json.loads(t)
        except ValueError:
            return e.code, t


get = lambda p: call("GET", p)
post = lambda p, b=None: call("POST", p, b if b is not None else {})


def wait(fn, sec=5):
    end = time.time() + sec
    while time.time() < end:
        if fn():
            return True
        time.sleep(0.2)
    return False


def tag(i):
    for t in get("/tags/values?prefix=" + i)[1]["tags"]:
        if t["id"] == i:
            return t
    return {}


def V(name, type, **k):
    return {"name": name, "type": type, **k}


def picture(w, h):
    px = b"".join(struct.pack("<H", ((x * 31 // w) << 11) | ((y * 63 // h) << 5) | 16) for y in range(h) for x in range(w))
    return b"FXP1" + struct.pack("<HHII", w, h, 1, 0) + px + bytes([255]) * (w * h)


PAGES = {"version": 1, "pages": [{"name": "Screens test", "objects": [
    {"type": "text", "x": 8, "y": 4, "w": 400, "h": 40, "text": "Screens test", "size": 32},
    {"type": "number", "x": 8, "y": 60, "w": 200, "h": 60, "tag": "plc.dbl", "label": "Set point x 2", "decimals": 2, "size": 32},
    {"type": "input", "x": 240, "y": 60, "w": 200, "h": 60, "tag": "plc.sp", "label": "Set point", "min": 0, "max": 100, "decimals": 1, "size": 24},
    {"type": "button", "x": 8, "y": 140, "w": 180, "h": 56, "tag": "plc.sw", "label": "Count", "action": "toggle"},
    {"type": "button", "x": 200, "y": 140, "w": 180, "h": 56, "tag": "plc.cnt", "label": "Reset", "action": "set", "value": 0, "color": "#d04030"},
    {"type": "number", "x": 400, "y": 140, "w": 200, "h": 60, "tag": "plc.cnt", "label": "Counted", "size": 24},
    {"type": "trend", "x": 8, "y": 210, "w": 440, "h": 180, "tags": ["plc.dbl", "plc.sp"], "min": 0, "max": 20, "minutes": 1},
    {"type": "picture", "x": 470, "y": 220, "w": 200, "h": 120, "picture": "scrtest"}]}]}


def main():
    ssh("rm -rf /tmp/scrbak; mkdir -p /tmp/scrbak; cp -a /etc/plc/. /tmp/scrbak/")
    print(f"== Screens on the Pi, {PI}")
    try:
        print("-- a test program (no outputs)")
        st, d = get("/plc/project")
        proj = {"cycleMs": 10, "blocks": [], "tests": [], "inputs": {}, "outputs": {"hold": [False] * 4},
                "globals": [V("sp", "REAL"), V("sw", "BOOL"), V("cnt", "UDINT"), V("dbl", "REAL"), V("MixedCase", "INT")],
                "programs": [{"name": "T_ST", "lang": "ST", "every": 1, "enabled": True, "vars": [],
                              "source": "dbl := sp * 2.0; IF sw THEN cnt := cnt + 1; END_IF;"}]}
        st, r = post("/plc/project", {"rev": d["rev"], "project": proj})
        st, r = post("/plc/apply", {"rev": r["rev"], "comment": "screens test"})
        check("applied", st == 200 and r.get("applied") is not False, r)
        post("/plc/run")
        check("running, its tags are there", wait(lambda: tag("plc.dbl").get("quality") == "good" and tag("plc.running").get("value") == 1, 8), (tag("plc.dbl"), tag("plc.running")))

        print("-- pages over REST (through nginx)")
        pic = picture(200, 120)
        st, r = call("POST", "/screens/pictures/scrtest", raw=pic)
        check("picture stored", st == 200 and r["width"] == 200 and r["bytes"] == len(pic), (st, r))
        t0 = time.time()
        st, r = post("/screens", PAGES)
        check("pages saved", st == 200 and len(r["pages"][0]["objects"]) == 8, (st, r))
        check("the display read them", wait(lambda: "screens: 1 pages, 8 objects" in ssh("tail -n 5 /var/log/miniplc-hmi.log"), 4),
              ssh("tail -n 5 /var/log/miniplc-hmi.log"))
        print(f"       (within {time.time() - t0:.1f} s)")
        check("file mode 0644", ssh("stat -c %a /etc/plc/screens.json /etc/plc/screens/scrtest.bin").split() == ["644", "644"], ssh("ls -l /etc/plc/screens.json /etc/plc/screens"))
        bad = json.loads(json.dumps(PAGES))
        bad["pages"][0]["objects"][2]["tag"] = "plc.sw"
        st, r = post("/screens", bad)
        check("an input on a BOOL is refused", st == 400 and "use a button" in r.get("error", ""), r)
        bad["pages"][0]["objects"][2]["tag"] = "io.do1"
        st, r = post("/screens", bad)
        check("an input on io.do1 is refused", st == 400 and "only change PLC variables" in r.get("error", ""), r)
        bad = json.loads(json.dumps(PAGES))
        bad["pages"][0]["objects"][3]["tag"] = "plc.sp"
        st, r = post("/screens", bad)
        check("toggle on a REAL is refused", st == 400 and "toggle needs a BOOL" in r.get("error", ""), r)
        same = lambda ps: [[{k: v for k, v in o.items() if v != ""} for o in p["objects"]] for p in ps]   # an empty label is written back
        check("the saved pages stay", same(get("/screens")[1]["pages"]) == same(PAGES["pages"]), get("/screens")[1]["pages"])
        st, r = call("DELETE", "/screens/pictures/scrtest")
        check("a picture in use is not deleted", st == 409, (st, r))

        print("-- setting PLC variables as the display does")
        r = plc("set plc.sp 4.2")
        check("set plc.sp 4.2", r == "ok", r)
        check("the program uses it: plc.dbl 8.4", wait(lambda: abs((tag("plc.dbl").get("value") or 0) - 8.4) < 1e-4), tag("plc.dbl"))
        r = plc("set plc.sw 1")
        c0 = tag("plc.cnt").get("value") or 0
        check("toggle on: plc.cnt counts", r == "ok" and wait(lambda: (tag("plc.cnt").get("value") or 0) > c0 + 50), (r, tag("plc.cnt")))
        r = plc("set plc.sw 0")
        time.sleep(0.3)
        c1 = tag("plc.cnt").get("value")
        time.sleep(0.5)
        check("toggle off: it stops", r == "ok" and tag("plc.cnt").get("value") == c1, (r, c1, tag("plc.cnt")))
        r = plc("set plc.cnt 0")
        check("set plc.cnt 0", r == "ok" and wait(lambda: tag("plc.cnt").get("value") == 0), (r, tag("plc.cnt")))
        r = plc("set plc.mixedcase 12")
        check("a variable named in mixed case, by its tag", r == "ok", r)
        for c, want in [("set plc.state 1", "error the program has no variable plc.state"),
                        ("set io.do1 1", "error only PLC variables (plc.*) can be set"),
                        ("set plc.sp 1e39", "error plc.sp takes"), ("set plc.cnt -1", "error plc.cnt takes 0 to 4294967295"),
                        ("set plc.sw 2", "error plc.sw takes 0 or 1"), ("set plc.cnt 1.5", "error plc.cnt takes whole numbers")]:
            r = plc(c)
            check(f"refused: {c}", r.startswith(want), r)
        log = ssh("grep 'set to' /var/log/plc-runtime.log | tail -n 6")
        check("each change is in the runtime's log", "[PLC] plc.sp set to 4.19999980926514 (was 0)" in log and "[PLC] plc.sw set to TRUE (was FALSE)" in log, log)
        rss = ssh("grep VmRSS /proc/$(pidof miniplc-hmi)/status").split()
        print(f"       (display memory now: {' '.join(rss[1:])})")
        post("/plc/stop")
        r = plc("set plc.sp 1")
        check("stopped: refused", r == "error the PLC is not running", r)
        check("plc.running is 0, so the display greys out buttons and inputs", wait(lambda: tag("plc.running").get("value") == 0), tag("plc.running"))
    finally:
        post("/plc/stop")
        ssh("/etc/init.d/plc-runtime stop >/dev/null 2>&1; rm -rf /etc/plc; mkdir /etc/plc; cp -a /tmp/scrbak/. /etc/plc/; rm -rf /tmp/scrbak; "
            "/etc/init.d/plc-firmware restart >/dev/null 2>&1; sleep 2; /etc/init.d/plc-runtime start >/dev/null 2>&1", timeout=90)
        print("(restored the device's PLC files, pages and run state)")
    print(f"{total - fails}/{total}" + ("  ALL PASS" if not fails else f"  {fails} FAILED"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
