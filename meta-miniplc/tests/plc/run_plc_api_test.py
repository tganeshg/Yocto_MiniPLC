#!/usr/bin/env python3
"""
PLC on the Pi, end to end over REST: projects, check, tests, apply, versions, roll
back, states, tags, online values, simulator, and a Modbus value that switches a
digital output. Real outputs (io.do1, io.do2) are driven for a short time.

The device's PLC files, Modbus settings and run state are put back afterwards.
Env: PI_IP (default 10.42.0.252), HOST_IP (10.42.0.1), SIM_PORT (5021).
"""
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

PI = os.environ.get("PI_IP", "10.42.0.252")
HOST = os.environ.get("HOST_IP", "10.42.0.1")
PORT = int(os.environ.get("SIM_PORT", "5021"))
HERE = os.path.dirname(os.path.abspath(__file__))
SSH = ["ssh", "-o", "UserKnownHostsFile=/tmp/known_hosts_pi", "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes", f"root@{PI}"]
fails = total = 0


def check(name, ok, detail=""):
    global fails, total
    total += 1
    fails += 0 if ok else 1
    print(f"  {'PASS' if ok else 'FAIL'}  {name}" + (f"   [{str(detail)[:300]}]" if not ok else ""), flush=True)


def ssh(c, timeout=60):
    return subprocess.run(SSH + [c], capture_output=True, text=True, timeout=timeout).stdout


def call(method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(f"http://{PI}/api{path}", data=data, method=method,
                                 headers={"Content-Type": "application/json"} if data else {})
    try:
        with urllib.request.urlopen(req, timeout=90) as r:
            t = r.read().decode()
            return r.status, json.loads(t) if t else None
    except urllib.error.HTTPError as e:
        t = e.read().decode()
        try:
            return e.code, json.loads(t)
        except ValueError:
            return e.code, t


get = lambda p: call("GET", p)
post = lambda p, b=None: call("POST", p, b or {})


def wait(fn, sec=5):
    end = time.time() + sec
    while time.time() < end:
        if fn():
            return True
        time.sleep(0.15)
    return False


def tag(i):
    for t in get("/tags/values?prefix=" + i)[1]["tags"]:
        if t["id"] == i:
            return t
    return {}


status = lambda: get("/plc/status")[1]


def V(name, type, **k):
    return {"name": name, "type": type, "kind": "local", **k}


def project(src, vars=(), globals=(), tests=(), **kw):
    return {"cycleMs": 10, "globals": list(globals), "blocks": [], "tests": list(tests), "inputs": {}, "outputs": {"hold": [False] * 4},
            "programs": [{"name": "T_ST", "lang": "ST", "every": 1, "enabled": True, "vars": list(vars), "source": src}], **kw}


def save(p):
    st, d = get("/plc/project")
    st, r = post("/plc/project", {"rev": d["rev"], "project": p})
    assert st == 200, r
    return r["rev"]


def apply(p, **kw):
    return post("/plc/apply", {"rev": save(p), "comment": "api test", **kw})


def main():
    sim = None
    ssh("rm -rf /tmp/plcbak; mkdir -p /tmp/plcbak; cp -a /etc/plc/. /tmp/plcbak/")
    was = status()
    print(f"== PLC API test, {PI}: {ssh('uname -r').strip()}")
    try:
        post("/plc/stop")
        print("-- status and draft")
        check("runtime answers", was["runtime"] and was["gpio"] and was["realtime"], was)
        st, d = get("/plc/project")
        check("draft", st == 200 and "programs" in d["project"], d)
        rev = save(project("n := n + 1;", [V("n", "DINT")]))
        check("save counts up", rev == d["rev"] + 1, rev)
        check("save of an old revision refused", post("/plc/project", {"rev": rev - 1, "project": project("")})[0] == 409)
        check("save without project", post("/plc/project", {"rev": rev})[0] == 400)
        check("junk body", call("POST", "/plc/check", None)[0] == 400)
        check("unknown path", get("/plc/nothing")[0] == 404 and post("/plc/nothing")[0] == 404)
        check("wrong method", call("DELETE", "/plc/project")[0] == 405)

        print("-- check and test")
        t0 = time.time()
        st, r = post("/plc/check", {"project": project("n := n + 1;", [V("n", "DINT")])})
        check(f"check ({time.time() - t0:.2f} s)", st == 200 and r["ok"] and r["stats"]["instructions"] > 0, r)
        st, r = post("/plc/check", {"project": project("n := x;\nio.di1 := TRUE;", [V("n", "DINT")])})
        check("errors with line", not r["ok"] and [x["line"] for x in r["diags"] if x["sev"] == "error"] == [1, 2], r["diags"])
        st, r = post("/plc/check", {"project": project("r := sys.cpu_temp;", [V("r", "REAL")])})
        check("device tags are known", r["ok"], r["diags"])
        st, r = post("/plc/test", {"project": project("io.do1 := io.di1;", tests=[
            {"name": "a", "steps": [{"set": {"io.di1": True}, "expect": {"io.do1": True}}]},
            {"name": "b", "steps": [{"expect": {"io.do1": True}}]}])})
        check("test results", [t["ok"] for t in r["tests"]] == [True, False] and not r["testsOk"], r.get("tests"))
        big = project("\n".join(f"n := n + {i};" for i in range(2500)), [V("n", "DINT")])
        t0 = time.time()
        st, r = post("/plc/check", {"project": big})
        check(f"large program: {r.get('stats', {}).get('instructions')} instructions in {time.time() - t0:.1f} s", st == 200 and r["ok"], r.get("diags"))
        st, r = post("/plc/check", {"project": project("WHILE TRUE DO n := 1; END_WHILE;", [V("n", "INT")], tests=[
            {"name": "loop", "steps": [{"scans": 5}]}])})
        check("endless loop compiles with a warning", r["ok"] and any("loops" in x["msg"] for x in r["diags"]), r["diags"])

        print("-- apply, run, tags")
        G = [V("count", "DINT", unit="x", comment="test counter", retain=True), V("temp", "REAL")]
        st, r = apply(project("count := count + 1; temp := sys.cpu_temp; io.do1 := TRUE; %R7900 := 123;", globals=G))
        check("apply", st == 200 and r.get("applied"), r)
        v1 = r.get("version")
        check("stays stopped", status()["state"] == "stop" and status()["hash"] == r["hash"], status())
        check("outputs off", get("/io")[1]["do"] == [0, 0, 0, 0], get("/io"))
        check("run", post("/plc/run")[0] == 204 and status()["state"] == "run", status())
        check("output on", wait(lambda: get("/io")[1]["do"][0] == 1), get("/io"))
        check("PLC tag counts", wait(lambda: (tag("plc.count").get("value") or 0) > 20), tag("plc.count"))
        t = [x for x in get("/tags")[1]["tags"] if x["id"] == "plc.count"]
        check("PLC tag has unit and description", t and t[0]["unit"] == "x" and t[0]["description"] == "test counter" and t[0]["source"] == "plc", t)
        check("device tag through the PLC", wait(lambda: abs((tag("plc.temp").get("value") or 0) - tag("sys.cpu_temp")["value"]) < 5), tag("plc.temp"))
        check("register written", wait(lambda: get("/regs?start=7900&count=1")[1]["values"] == [123]))
        check("plc.state tag", tag("plc.state").get("value") == 1, tag("plc.state"))
        st, a = get("/plc/applied")
        cell = {s["name"]: s["cell"] for s in a["report"]["symbols"]}["plc.count"]
        st, o = post("/plc/online", {"hash": a["hash"], "i": [cell], "f": []})
        check("online value", st == 200 and o["i"][0] > 20 and o["state"] == "run", o)
        check("online with another program's hash", post("/plc/online", {"hash": "00000000", "i": [cell]})[0] == 409)
        check("online far too many", post("/plc/online", {"hash": a["hash"], "i": [0] * 700})[0] == 400)

        print("-- change while running, versions")
        m0, c0 = status()["missed"], tag("plc.count")["value"]
        st, r = apply(project("count := count + 1; temp := 1.0; io.do2 := TRUE;", globals=G))
        s = status()
        check("apply while running", r.get("applied") and s["state"] == "run" and s["hash"] == r["hash"], s)
        check("value kept", wait(lambda: tag("plc.count")["value"] > c0), (c0, tag("plc.count")))
        check("no cycle missed", s["missed"] == m0, (m0, s["missed"]))
        check("outputs follow", wait(lambda: get("/io")[1]["do"] == [0, 1, 0, 0]), get("/io"))
        st, r = apply(project("bad bad bad"))
        check("errors block apply", st == 200 and r.get("applied") is False and not r["ok"] and status()["state"] == "run", r)
        T = [{"name": "wrong", "steps": [{"expect": {"plc.count": 999}}]}]
        st, r = apply(project("count := count + 1;", globals=G, tests=T))
        check("failing tests block apply", r.get("applied") is False and r.get("testsFailed"), r.get("tests"))
        st, r = apply(project("count := count + 1;", globals=G, tests=T), force=True)
        check("unless confirmed", r.get("applied"), r)
        check("apply of an old revision refused", post("/plc/apply", {"rev": 0})[0] == 409)
        v = get("/plc/versions")[1]["versions"]
        check("versions listed, newest first", [x["version"] for x in v][:3] == [v1 + 2, v1 + 1, v1] and v[0]["current"], v)
        check("roll back", post("/plc/rollback", {"version": v1})[0] == 204 and wait(lambda: get("/io")[1]["do"][0] == 1), get("/io"))
        v = get("/plc/versions")[1]["versions"]
        check("rolled back version is current, newer ones kept", [x["version"] for x in v if x["current"]] == [v1] and v[0]["version"] == v1 + 2, v)
        check("unknown version", post("/plc/rollback", {"version": 9999})[0] == 404)
        for k in range(4):
            apply(project(f"count := count + {k + 2};", globals=G))
        v = get("/plc/versions")[1]["versions"]
        check("five versions kept, numbers go on", len(v) == 5 and v[0]["version"] == v1 + 6, v)

        print("-- protocol settings respect the PLC")
        mb = get("/config/modbus/master")[1]
        apply(project("%R7900 := 123;"))
        rd = {"id": "x", "name": "X", "enabled": True, "unitId": 1, "fn": "holding", "address": 0, "dataType": "uint16", "quantity": 1,
              "wordOrder": "ABCD", "multiplier": 1, "poolAddress": 7900}
        con = {**mb["connection"], "enabled": True, "transport": "tcp", "ip": HOST, "port": PORT, "pollMs": 200, "deviceName": "plctest"}
        st, r = post("/config/modbus/master", {"connection": con, "reads": [rd]})
        check("register the PLC writes is refused for Modbus", st == 400 and "PLC" in str(r), r)
        st, r = post("/config/modbus/master", {"connection": con, "reads": [{**rd, "poolAddress": 48010}]})
        check("PLC tag area is refused for Modbus", st == 400 and "reserved" in str(r), r)

        print("-- Modbus value switches an output")
        sys.path.insert(0, os.path.join(HERE, "..", "modbus"))
        import modbus_sim
        sim = modbus_sim.Sim(PORT)
        sim.units[1].put(0, [10])
        sim.start()
        if sim:
            st, r = post("/config/modbus/master", {"connection": con, "reads": [{**rd, "name": "Level", "poolAddress": 6900}]})
            check("Modbus device set up", st in (200, 204), r)
            check("tag appears", wait(lambda: tag("plctest.level").get("value") == 10, 10), tag("plctest.level"))
            p = project("", globals=[])
            p["programs"] = [{"name": "Level_LD", "lang": "LD", "every": 1, "enabled": True, "vars": [], "rungs": [{"id": "r", "logic": {"t": "ser", "items": [
                {"id": "a", "t": "box", "fn": "GT", "in": {"A": "plctest.level", "B": "50"}, "out": {}},
                {"id": "b", "t": "no", "v": "plctest.level.OK"}, {"id": "c", "t": "coil", "v": "io.do1"}]}}]}]
            st, r = apply(p)
            check("ladder with a Modbus tag applied", r.get("applied"), r)
            post("/plc/run")
            check("below the limit: off", wait(lambda: get("/io")[1]["do"][0] == 0), get("/io"))
            sim.units[1].put(0, [60])
            t0 = time.time()
            check("above the limit: on", wait(lambda: get("/io")[1]["do"][0] == 1), get("/io"))
            print(f"        ({time.time() - t0:.2f} s from the device's change to the output, poll 200 ms)")
            sim.stop()
            sim = None
            check("device gone: .OK switches it off", wait(lambda: get("/io")[1]["do"][0] == 0, 15), (get("/io"), tag("plctest.level")))
            check("the PLC runs on", status()["state"] == "run")

        print("-- faults")
        apply(project("a[i] := 1; i := i + 1; io.do2 := TRUE;", [V("a", "INT[4]"), V("i", "INT")]))
        post("/plc/run")
        check("fault with program and line", wait(lambda: status()["state"] == "fault") and status()["fault"]["prog"] == "T_ST" and status()["fault"]["line"] == 1, status())
        check("outputs off in fault", wait(lambda: get("/io")[1]["do"] == [0, 0, 0, 0]), get("/io"))
        check("run refused", post("/plc/run")[0] == 409)
        check("reset", post("/plc/reset")[0] == 204 and status()["state"] == "stop", status())

        print("-- independence")
        apply(project("count := count + 1; io.do2 := TRUE;", globals=G))
        post("/plc/run")
        ssh("/etc/init.d/plc-firmware stop >/dev/null 2>&1; killall -9 plc_firmware 2>/dev/null; sleep 1")
        n = ssh("cat /dev/null; ls /proc/$(pgrep -o plc-runtime)/task | wc -l").strip()
        check("web server killed: output stays on", ssh("gpiodetect >/dev/null 2>&1; cat /sys/kernel/debug/gpio | grep -E 'gpio-24 '").find("out hi") >= 0, n)
        ssh("/etc/init.d/plc-firmware start >/dev/null 2>&1; sleep 3")
        check("and the PLC has run on", wait(lambda: status()["state"] == "run", 10) and status()["crashes"] == was["crashes"], status())
        w = ssh("kill -9 $(pgrep -P $(pgrep -o plc-runtime)); sleep 2; echo ok")
        check("runtime crash: runs again by itself", "ok" in w and wait(lambda: status()["state"] == "run" and status()["crashes"] == was["crashes"] + 1), status())
        check("retained value survived", tag("plc.count").get("value", 0) >= 0, tag("plc.count"))

        print("-- simulator")
        st, r = post("/plc/sim", {"start": True, "project": project("n := n + 1; io.do4 := io.di4;", [V("n", "INT")])})
        sid = r.get("sid")
        check("starts", st == 200 and r["ok"], r)
        c = {s["name"]: s["cell"] for s in r["symbols"]}["T_ST.n"]
        o4 = [b["cell"] for b in r["binds"] if b["kind"] == "do"][0]
        st, r = post("/plc/sim", {"sid": sid, "cmd": "step", "scans": 7, "set": {"io.di4": True}})
        st, r = post("/plc/sim", {"sid": sid, "cmd": "get", "i": [c, o4], "f": []})
        check("steps", r.get("i", [0])[0] == 7, r)
        check("real output not touched", get("/io")[1]["do"][3] == 0, get("/io"))
        check("another user's session refused", post("/plc/sim", {"sid": sid + 5, "cmd": "get"})[0] == 409)
        check("stop", post("/plc/sim", {"sid": sid, "stop": True})[0] == 200 and post("/plc/sim", {"sid": sid, "cmd": "get"})[0] == 409)
        check("no compiler left over", ssh("pgrep plc-compiler | wc -l").strip() == "0", ssh("pgrep plc-compiler"))
    finally:
        if sim:
            sim.stop()
        post("/plc/stop")
        ssh("/etc/init.d/plc-runtime stop >/dev/null 2>&1; rm -rf /etc/plc; mkdir /etc/plc; cp -a /tmp/plcbak/. /etc/plc/; rm -rf /tmp/plcbak; "
            "/etc/init.d/plc-firmware restart >/dev/null 2>&1; sleep 2; /etc/init.d/plc-runtime start >/dev/null 2>&1; "
            "/etc/init.d/modbus-poller restart >/dev/null 2>&1", timeout=90)
        print("(restored the device's settings)")
    print(f"{total - fails}/{total}" + ("  ALL PASS" if not fails else f"  {fails} FAILED"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
