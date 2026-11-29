#!/usr/bin/env python3
"""
Modbus on the Pi, end to end: device (modbus_sim.py) -> modbus-poller -> tags ->
GET /api/tags/values.  Every data type and byte order, then everything that can go
wrong, checking that nothing untrustworthy is shown as good, that one bad reading
does not stop the others, and that the HMI is never held up.

Modbus TCP only; RTU needs a serial device. Runs its own simulator and restores the
Pi's settings.
Env: PI_IP (10.42.0.252), HOST_IP (10.42.0.1), SIM_PORT (5020). Pure stdlib.
"""
import copy
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

import modbus_sim as ms

PI_IP = os.environ.get("PI_IP", "10.42.0.252")
HOST_IP = os.environ.get("HOST_IP", "10.42.0.1")
PORT = int(os.environ.get("SIM_PORT", "5020"))
SSH = ["ssh", "-o", "UserKnownHostsFile=/tmp/known_hosts_pi", "-o", "StrictHostKeyChecking=no",
       "-o", "BatchMode=yes", f"root@{PI_IP}"]
CFG, TAGS = "/etc/plc/modbus_master.json", "/etc/plc/tags.json"
fails = 0


def check(name, ok, detail=""):
    global fails
    fails += 0 if ok else 1
    print(f"  {'PASS' if ok else 'FAIL'}  {name}" + (f"   [{detail}]" if detail != "" else ""), flush=True)


def ssh(cmd, data=None):
    return subprocess.run(SSH + [cmd], capture_output=True, text=True, timeout=60, input=data).stdout.strip()


def http(method, path, body=None):
    req = urllib.request.Request(f"http://{PI_IP}/api{path}", method=method,
                                 data=json.dumps(body).encode() if body is not None else None)
    try:
        with urllib.request.urlopen(req, timeout=40) as r:
            t = r.read().decode()
            return r.status, json.loads(t) if t else None
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode()


def vals(prefix="modbus1."):
    return {t["id"][len(prefix):]: t for t in http("GET", f"/tags/values?prefix={prefix}")[1]["tags"]}


def q(name, v=None):
    x = (v or vals()).get(name)
    return (x["quality"] + ("/" + x["reason"] if x["reason"] else "")) if x else None


def status():
    return http("GET", "/config/modbus/master/status")[1]


def wait(cond, limit):
    t0 = time.time()
    while time.time() - t0 < limit:
        try:
            if cond():
                return round(time.time() - t0, 1)
        except (KeyError, OSError, TypeError, AttributeError):
            pass
        time.sleep(0.2)
    return None


def allq(want):
    return lambda: {t["quality"] for t in vals().values()} == {want}


def rd(name, addr, pool, dt="uint16", fn="holding", **kw):
    return dict(dict(name=name, enabled=True, unitId=1, fn=fn, address=addr, dataType=dt, quantity=1,
                     wordOrder="ABCD", multiplier=1, poolAddress=pool), **kw)


def cfg(reads, **conn):
    return {"connection": dict({"enabled": True, "transport": "tcp", "ip": HOST_IP, "port": PORT, "pollMs": 500}, **conn),
            "reads": reads}


def save(c):
    t0 = time.time()
    st, d = http("POST", "/config/modbus/master", c)
    if st != 204:
        raise SystemExit(f"save failed: {st} {d}")
    return time.time() - t0


def workers():
    sup = ssh("cat /run/modbus-poller.pid 2>/dev/null")
    allp = ssh("pidof modbus-poller").split()
    return sup, next((p for p in allp if p != sup), None)


BASIC = [rd("A", 0, 7000), rd("B", 1, 7001), rd("C", 2, 7002)]


def main():
    print(f"== Modbus test  PI={PI_IP}  device={HOST_IP}:{PORT}")
    ssh(f"rm -rf /tmp/mt; mkdir -p /tmp/mt; cp -p {CFG} {TAGS} /tmp/mt/ 2>/dev/null; rm -f {CFG} {TAGS}")
    sim = ms.Sim(PORT)
    u = sim.units[1]
    u.put(0, [11, 22, 33])
    try:
        sim.start()
        others = ssh("pidof miniplc-hmi; pidof dlms-poller")
        values(sim, u)
        errors(sim)
        rate(sim)
        device_faults(sim)
        hmi(sim)
        poller_faults(sim)
        changes(sim, u)
        check("HMI and dlms-poller were never restarted",
              ssh("pidof miniplc-hmi; pidof dlms-poller") == others)
    finally:
        sim.stop()
        ssh(f"rm -f {CFG} {TAGS}; cp -p /tmp/mt/* /etc/plc/ 2>/dev/null; rm -rf /tmp/mt; "
            "kill -CONT $(pidof modbus-poller) 2>/dev/null; /etc/init.d/modbus-poller restart </dev/null >/dev/null 2>&1")
        print("\n(restored the Pi's settings)")
    print(f"\n{'ALL PASS' if fails == 0 else str(fails) + ' FAILED'}")
    return 0 if fails == 0 else 1


def values(sim, u):
    print("\n-- values: every type and byte order")
    reads, want = [], {}
    pool, addr = 7000, 100

    def add(name, dt, fmt, value, order="ABCD", expect=None, **kw):
        nonlocal pool, addr
        w = ms.words(value, fmt, order)
        u.put(addr, w)
        reads.append(rd(name, addr, pool, dt, wordOrder=order, **kw))
        want[name] = value if expect is None else expect
        addr += len(w)
        pool += len(w)

    add("u16", "uint16", "H", 65535)
    add("u16s", "uint16", "H", 0x1234, "BADC")
    add("i16", "int16", "h", -5)
    for o in ("ABCD", "BADC", "CDAB", "DCBA"):
        k = o.lower()
        add("u32_" + k, "uint32", "I", 0x12345678, o)
        add("f32_" + k, "float32", "f", -2.5, o)
        add("u64_" + k, "uint64", "Q", 0x1122334455667788, o)
        add("f64_" + k, "float64", "d", 1234.5678, o)
    add("i32", "int32", "i", -70000)
    add("i64", "int64", "q", -(2 ** 62))
    add("scaled", "uint16", "H", 235, expect=23.5, multiplier=0.1)
    w = ms.words(1.5, "f") + ms.words(-3.0, "f") + ms.words(1e6, "f")
    u.put(300, w)
    reads.append(rd("arr", 300, 7300, "float32", quantity=3))
    want["arr"] = [1.5, -3, 1000000]
    u.put(320, ms.text("FlexiDon iX", 6))
    reads.append(rd("text", 320, 7320, "string", length=11))
    want["text"] = "FlexiDon iX"
    u.put(330, [int.from_bytes(x.to_bytes(2, "big")[::-1], "big") for x in ms.text("swap", 2)])
    reads.append(rd("textswap", 330, 7330, "string", length=4, wordOrder="BADC"))
    want["textswap"] = "swap"
    u.put(340, [0x0008, 0, 0xFFFF])
    reads.append(rd("bit3", 340, 7340, "bool", bit=3, quantity=3))
    want["bit3"] = [True, False, True]
    pattern = [1, 0, 0, 1, 1, 1, 0, 1, 0, 0, 1, 1]
    for i, b in enumerate(pattern):
        u.coils[i], u.discrete[50 + i] = b, 1 - b
    reads.append(rd("coils", 0, 7350, "bool", "coil", quantity=12))
    want["coils"] = [bool(b) for b in pattern]
    reads.append(rd("discrete", 50, 7370, "bool", "discrete", quantity=12))
    want["discrete"] = [not b for b in pattern]
    u.put(7, [777], "input")
    reads.append(rd("input", 7, 7390, "uint16", "input"))
    want["input"] = 777
    reads.append(rd("unused", 9999, 7395, enabled=False))

    save(cfg(reads))
    t = wait(allq("good"), 20)
    v = vals()
    check("all good, disabled reading has no tag", t is not None and len(v) == len(want), f"{len(v)} tags, {t} s")
    wrong = {k: (v[k]["value"], x) for k, x in want.items()
             if k not in v or (v[k]["value"] != x and not (isinstance(x, float) and abs(v[k]["value"] - x) < 1e-6)
                               and not (isinstance(x, int) and abs(x) > 2 ** 53 and int(v[k]["raw"]) == x))}
    check("every value is right", not wrong, wrong or f"{len(want)} values")
    a = next(r for r in reads if r["name"] == "u32_abcd")["poolAddress"]
    b = next(r for r in reads if r["name"] == "u32_dcba")["poolAddress"]
    regs = http("GET", f"/regs?start={a}&count=2")[1]["values"], http("GET", f"/regs?start={b}&count=2")[1]["values"]
    check("pool holds them low word first", regs == ([0x5678, 0x1234], [0x5678, 0x1234]), regs)
    st = status()
    check("status", st["connected"] and st["enabled"] and st["pollerRunning"] and st["errorCount"] == 0 and
          st["successCount"] > 0, st)


def errors(sim):
    print("\n-- one reading or unit fails, the others carry on")
    sim.units[2] = ms.Unit()
    sim.units[2].put(0, [222])
    sim.units[7] = ms.Unit()
    sim.silent = {7}
    sim.gateway = {5}
    save(cfg([rd("First", 0, 7000), rd("Missing", 4000, 7001), rd("After", 1, 7002),
              rd("Gw1", 0, 7010, unitId=5), rd("Gw2", 1, 7011, unitId=5),
              rd("Quiet1", 0, 7020, unitId=7), rd("Quiet2", 1, 7021, unitId=7), rd("Quiet3", 2, 7022, unitId=7),
              rd("Other", 0, 7030, unitId=2), rd("Last", 2, 7031)], pollMs=1000))
    wait(lambda: q("last") == "good" and q("quiet3") == "bad/no-connection", 25)
    time.sleep(4)
    v = vals()
    check("address the device does not have: rejected", q("missing", v) == "bad/rejected", q("missing", v))
    check("unit behind a gateway not answering: no connection",
          {q("gw1", v), q("gw2", v)} == {"bad/no-connection"}, (q("gw1", v), q("gw2", v)))
    check("silent unit: no connection", {q(f"quiet{i}", v) for i in (1, 2, 3)} == {"bad/no-connection"})
    good = {k: v[k]["raw"] for k in ("first", "after", "other", "last") if q(k, v) == "good"}
    check("all others good and right", good == {"first": 11, "after": 22, "other": 222, "last": 33}, good)
    mark = time.time()
    time.sleep(10)
    log = [x for x in sim.log if x[0] > mark]
    quiet, first = [x for x in log if x[1] == 7], [x for x in log if x[1] == 1 and x[3] == 0]
    check("a silent unit costs one timeout per cycle, not one per reading",
          0 < len(quiet) <= len(first) + 1 and {x[3] for x in quiet} == {0}, f"{len(quiet)} requests in {len(first)} cycles")
    st = status()
    check("status: connected, poller running, errors counted", st["connected"] and st["pollerRunning"] and st["errorCount"] > 0, st)
    t = save(cfg(BASIC))
    check("saving while a unit is silent stays below the web page's 5 s limit", t < 5, f"{t:.1f} s")
    sim.silent, sim.gateway = set(), set()


def rate(sim):
    print("\n-- poll rate setting")
    for ms_, lo, hi in ((200, 30, 42), (2500, 2, 5)):
        save(cfg(BASIC, pollMs=ms_))
        wait(allq("good"), 15)
        mark = time.time()
        time.sleep(8)
        n = len([x for x in sim.log if x[0] > mark and x[3] == 0])
        # 250 ms tick: 200 ms comes out as 250 ms
        check(f"pollMs {ms_}: polls in 8 s", (28 if ms_ == 200 else lo) <= n <= hi, n)


def device_faults(sim):
    print("\n-- device faults")
    save(cfg(BASIC))
    wait(allq("good"), 15)
    sim.stop()
    t = wait(allq("bad"), 20)
    check("device off: bad / no connection, value kept", t is not None and q("a") == "bad/no-connection" and
          vals()["a"]["raw"] == 11, f"{t} s")
    st = status()
    check("status: disconnected, poller running", not st["connected"] and st["pollerRunning"], st)
    sim.start()
    t = wait(allq("good"), 25)
    check("device back: good", t is not None, f"{t} s")

    sim.close_after = True
    e0 = status()["errorCount"]
    time.sleep(6)
    check("device closes the connection after every answer: still good, no errors",
          allq("good")() and status()["errorCount"] == e0 and max(x["ageMs"] for x in vals().values()) < 2000,
          f"errors +{status()['errorCount'] - e0}, ages {[x['ageMs'] for x in vals().values()]}")
    sim.close_after = False

    for kind in ("bytes", "tid", "late"):
        sim.units[1].put(0, [1011, 1022, 1033])
        sim.garbage = kind
        seen = set()
        end = time.time() + 9
        while time.time() < end:
            seen |= {(k, x["raw"]) for k, x in vals().items() if x["quality"] == "good" and x["ageMs"] < 1500}
            time.sleep(0.1)
        ok = {("a", 11), ("b", 22), ("c", 33), ("a", 1011), ("b", 1022), ("c", 1033)}
        check(f"garbled answers ({kind}): no wrong value is ever good", seen <= ok, sorted(seen - ok) or "none")
        sim.garbage = None
        sim.units[1].put(0, [11, 22, 33])
        t = wait(lambda: allq("good")() and {k: x["raw"] for k, x in vals().items()} == {"a": 11, "b": 22, "c": 33}, 25)
        check("  recovers", t is not None, f"{t} s")


def hmi(sim):
    print("\n-- the screen is never held up")
    sim.blackhole = True
    t = wait(allq("bad"), 25)
    check("device connects but never answers: bad", t is not None, f"{t} s")
    beats, end = [], time.time() + 15
    while time.time() < end:
        beats.append(vals("sys.")["heartbeat"]["raw"])
        time.sleep(0.25)
    gaps = max(len([1 for b in beats if b == x]) for x in set(beats)) * 0.25
    check("HMI ticks every second meanwhile", beats[-1] - beats[0] >= 14 and gaps < 2, f"{beats[-1] - beats[0]} ticks in 15 s, longest pause {gaps} s")
    check("status: poller running", status()["pollerRunning"])
    sim.blackhole = False
    t = wait(allq("good"), 25)
    check("answers again: good", t is not None, f"{t} s")


def poller_faults(sim):
    print("\n-- poller hung, crashed, killed, stopped")
    save(cfg(BASIC))
    http("POST", "/config/tags", {"tags": {f"modbus1.{k}": {"staleMs": 3000} for k in "abc"}})
    wait(allq("good"), 15)
    sup, w = workers()
    ssh(f"kill -STOP {w}")
    t = wait(allq("stale"), 15)
    check("hung: stale", t is not None, f"{t} s")
    t = wait(lambda: not status()["pollerRunning"] and not status()["connected"], 15)
    check("status: poller not running, not connected", t is not None, f"{t} s")
    ssh(f"kill -CONT {w}")
    check("resumes: good", wait(allq("good"), 15) is not None)
    ssh(f"kill -SEGV {w}")
    t = wait(lambda: workers()[1] not in (None, w) and allq("good")(), 20)
    check("crashed: supervisor restarts it, good again", t is not None and workers()[0] == sup, f"{t} s")
    ssh("kill -KILL $(pidof modbus-poller)")
    check("killed: stale", wait(allq("stale"), 15) is not None)
    ssh("/etc/init.d/modbus-poller restart </dev/null >/dev/null 2>&1")
    check("started: good", wait(allq("good"), 15) is not None)
    ssh("/etc/init.d/modbus-poller stop </dev/null >/dev/null 2>&1")
    st = status()
    check("stopped: not running, 'enabled' follows the settings", not st["pollerRunning"] and not st["connected"] and st["enabled"], st)
    check("no process left", ssh("pidof modbus-poller") == "")
    ssh("/etc/init.d/modbus-poller start </dev/null >/dev/null 2>&1")
    wait(allq("good"), 15)


def changes(sim, u):
    print("\n-- settings changed")
    c = copy.deepcopy(BASIC)
    c[0]["address"] = 2                       # A now reads register 2 (33), same name and pool address
    save(cfg(c))
    seen, end = set(), time.time() + 10
    while time.time() < end:
        x = vals()["a"]
        seen.add((x["quality"], x["raw"]))
        if ("good", 33) in seen:
            break
        time.sleep(0.05)
    check("other register: the old value is never shown as good", ("good", 11) not in seen and ("good", 33) in seen, sorted(seen, key=str))
    u.put(400, ms.words(70000, "I"))
    save(cfg([rd("W", 400, 7000, "uint32")]))
    wait(allq("good"), 15)
    save(cfg([rd("W", 400, 7000, "uint32", wordOrder="CDAB")]))
    swapped = ms.words(70000, "I")
    want = swapped[1] << 16 | swapped[0]
    seen, end = set(), time.time() + 10
    while time.time() < end and ("good", want) not in seen:
        x = vals()["w"]
        seen.add((x["quality"], x["raw"]))
        time.sleep(0.05)
    check("byte order changed: the same", ("good", 70000) not in seen and ("good", want) in seen, sorted(seen, key=str))
    save(cfg(BASIC, deviceName="boiler"))
    check("device renamed", wait(lambda: vals("boiler.")["a"]["quality"] == "good", 15) is not None and not vals())
    save(cfg(BASIC, deviceName="modbus1"))
    wait(allq("good"), 15)
    _, w = workers()
    ssh("/etc/init.d/plc-firmware restart </dev/null >/dev/null 2>&1")
    t = wait(lambda: allq("good")() and len(vals()) == 3, 20)
    check("firmware restart: still good, poller untouched", t is not None and workers()[1] == w, f"{t} s")
    http("POST", "/config/tags", {"tags": {f"modbus1.{k}": {"staleMs": 3000} for k in "abc"}})
    save(cfg(BASIC, enabled=False))
    check("disabled: stale", wait(allq("stale"), 15) is not None)
    st = status()
    check("status: disabled", not st["enabled"] and not st["connected"] and st["pollerRunning"], st)


if __name__ == "__main__":
    sys.exit(main())
