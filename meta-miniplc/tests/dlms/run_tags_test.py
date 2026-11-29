#!/usr/bin/env python3
"""
DLMS tags on the Pi, end to end: meter (dlms_sim.py) -> dlms-poller -> tags ->
GET /api/tags/values.  Checks values and scaling, and that a value which cannot be
trusted is never shown as good: refused object, wrong type, meter gone, poller
hung / killed / stopped, changed OBIS code, firmware restart.
Also the HMI's sys.* tags.

Starts its own simulator; restores the Pi's DLMS settings and tag edits.
Env: PI_IP, HOST_IP, SIM_PORT (see run_phase2_test.py).
"""
import copy
import json
import os
import sys
import time
import urllib.error
import urllib.request

os.environ.setdefault("SIM_PORT", "4060")
import run_phase2_test as p2   # noqa: E402

fails = 0
CFG, TAGS = p2.seed.CONFIG_PATH, "/etc/plc/tags.json"


def check(name, ok, detail=""):
    global fails
    fails += 0 if ok else 1
    print(f"  {'PASS' if ok else 'FAIL'}  {name}" + (f"   [{detail}]" if detail != "" else ""), flush=True)


def ssh(cmd):
    return p2.ssh(cmd, check=False).strip()


def http(method, path, body=None):
    req = urllib.request.Request(f"http://{p2.PI_IP}/api{path}", method=method,
                                 data=json.dumps(body).encode() if body is not None else None)
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            t = r.read().decode()
            return r.status, json.loads(t) if t else None
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode()


def vals(prefix="meter1."):
    return {t["id"][len(prefix):]: t for t in http("GET", f"/tags/values?prefix={prefix}")[1]["tags"]}


def q(name):
    v = vals().get(name)
    return (v["quality"] + ("/" + v["reason"] if v["reason"] else "")) if v else None


def wait(cond, limit):
    t0 = time.time()
    while time.time() - t0 < limit:
        try:
            if cond():
                return round(time.time() - t0, 1)
        except (KeyError, OSError, TypeError):
            pass
        time.sleep(0.3)
    return None


def allq(want):
    return lambda: {t["quality"] for t in vals().values()} == {want}


def config():
    c = p2.seed.master_config(p2.HOST_IP, p2.SIM_PORT)
    for r in c["reads"]:
        r["unit"] = {"E_IMP": "Wh", "P_IMP": "W", "U_L1": "V", "I_L1": "A", "FREQ": "Hz"}[r["name"]]
    return c


def save(c):
    st, d = http("POST", "/config/dlms/master", c)
    if st != 204:
        raise SystemExit(f"save failed: {st} {d}")


def workers():
    sup = ssh("cat /run/dlms-poller.pid 2>/dev/null")
    allp = ssh("pidof dlms-poller").split()
    return sup, next((p for p in allp if p != sup), None)


def main():
    print(f"== DLMS tag test  PI={p2.PI_IP}  HOST={p2.HOST_IP}:{p2.SIM_PORT}")
    ssh(f"rm -rf /tmp/dt; mkdir -p /tmp/dt; cp -p {CFG} {TAGS} /tmp/dt/ 2>/dev/null; rm -f {CFG} {TAGS}")
    sim = None
    try:
        sim = p2.start_sim()

        print("\n-- values")
        save(config())
        t = wait(allq("good"), 25)
        v = vals()
        check("all five tags become good", t is not None and len(v) == 5, f"{t} s")
        want = {"e_imp": (1234567, 1234567), "p_imp": (1500, 1500), "u_l1": (2301, 230.1), "i_l1": (1234, 12.34),
                "freq": (5002, 50.02)}
        check("raw and scaled values", {k: (x["raw"], x["value"]) for k, x in v.items()} == want,
              {k: x["value"] for k, x in v.items()})
        check("age stays below two polls", all(x["ageMs"] < 2500 for x in v.values()), [x["ageMs"] for x in v.values()])

        print("\n-- one reading fails, the others carry on")
        c = config()
        c["reads"] += [
            {"name": "Missing", "obis": "1.0.99.99.0.255", "dataType": "uint32", "poolAddress": 6200},
            {"name": "Small", "obis": "1.0.1.8.0.255", "dataType": "uint16", "poolAddress": 6210},
            {"name": "Text", "obis": "0.0.42.0.0.255", "objectType": "data", "dataType": "uint32", "poolAddress": 6220},
            {"name": "Last", "obis": "1.0.32.7.0.255", "dataType": "float32", "poolAddress": 6230}]
        save(c)
        wait(lambda: q("last") == "good" and q("text") != "waiting", 25)
        check("object the meter does not have: rejected", q("missing") == "bad/rejected", q("missing"))
        check("1234567 in 16 bits: out of range, not a wrapped number",
              q("small") == "bad/out-of-range" and vals()["small"]["value"] is None, vals()["small"])
        check("text in a number: bad type", q("text") == "bad/bad-type", q("text"))
        check("the reading after them is good", q("last") == "good" and vals()["last"]["value"] == 2301, vals()["last"]["value"])
        check("the first five are still good", all(q(k) == "good" for k in want))
        check("failures are counted", vals()["missing"]["errors"] > 0 and vals()["e_imp"]["errors"] == 0)

        print("\n-- meter gone and back")
        save(config())
        wait(allq("good"), 25)
        p2.stop_sim(sim)
        sim = None
        t = wait(allq("bad"), 25)
        check("all bad / no connection", t is not None and q("freq") == "bad/no-connection", f"{t} s {q('freq')}")
        check("last value and its age are kept", vals()["u_l1"]["value"] == 230.1 and vals()["u_l1"]["ageMs"] > 0)
        sim = p2.start_sim()
        t = wait(allq("good"), 40)
        check("good again", t is not None, f"{t} s")

        print("\n-- poller hung, killed, stopped")
        http("POST", "/config/tags", {"tags": {f"meter1.{k}": {"staleMs": 4000} for k in want}})
        wait(allq("good"), 15)
        sup, w = workers()
        ssh(f"kill -STOP {w}")
        t = wait(allq("stale"), 15)
        check("hung: stale", t is not None, f"{t} s")
        ssh(f"kill -CONT {w}")
        t = wait(allq("good"), 25)
        check("resumes: good", t is not None, f"{t} s")
        ssh(f"kill -KILL {sup} {w}")
        t = wait(allq("stale"), 15)
        check("killed: stale", t is not None, f"{t} s")
        ssh("/etc/init.d/dlms-poller restart </dev/null >/dev/null 2>&1")
        t = wait(allq("good"), 25)
        check("started again: good", t is not None, f"{t} s")

        print("\n-- reading changed, same name and address")
        c = config()
        c["reads"][1]["obis"] = "1.0.1.8.0.255"     # P_IMP now reads the energy register
        before = vals()["p_imp"]
        save(c)
        seen = []
        end = time.time() + 12
        while time.time() < end:
            x = vals()["p_imp"]
            seen.append((x["quality"], x["raw"]))
            if x["quality"] == "good" and x["raw"] == 1234567:
                break
            time.sleep(0.05)
        check("the old quantity is never shown as good", ("good", 1500) not in seen and before["raw"] == 1500,
              sorted(set(seen), key=str))
        check("the new one arrives", seen[-1] == ("good", 1234567), seen[-1])
        c2 = copy.deepcopy(config())
        c2["connection"]["port"] = 9                  # another meter (nobody there)
        save(c2)
        check("another meter: old values are dropped at once", all(x["value"] is None for x in vals().values()),
              {k: (x["quality"], x["value"]) for k, x in vals().items()})
        # A poller on old settings must not write into the new tags.
        save(config())
        wait(allq("good"), 25)
        sup, w = workers()
        ssh(f"kill -STOP {sup}")
        c = config()
        c["reads"][1]["obis"] = "1.0.1.8.0.255"
        p2.ssh(f"cat > {CFG} <<'EOF'\n{json.dumps(c)}\nEOF\n")     # by hand: poller not restarted
        t = wait(lambda: q("p_imp") == "waiting", 8)
        time.sleep(3)
        check("poller still on old settings: that tag stays waiting, others good",
              t is not None and q("p_imp") == "waiting" and q("freq") == "good", (q("p_imp"), q("freq")))
        ssh(f"kill -CONT {sup}; /etc/init.d/dlms-poller restart </dev/null >/dev/null 2>&1")
        check("after its restart: good", wait(lambda: q("p_imp") == "good" and vals()["p_imp"]["raw"] == 1234567, 25) is not None)

        print("\n-- renaming, firmware restart, disabling")
        c = config()
        c["reads"][0]["name"] = "Energy total"
        save(c)
        check("renamed tag is good", wait(lambda: q("energy_total") == "good", 25) is not None and "e_imp" not in vals())
        save(config())
        wait(allq("good"), 25)
        _, w = workers()
        ssh("/etc/init.d/plc-firmware stop </dev/null >/dev/null 2>&1; sleep 6; "
            "/etc/init.d/plc-firmware start </dev/null >/dev/null 2>&1")
        t = wait(lambda: len(vals()) == 5, 20)
        check("firmware was away 6 s: tags were updated meanwhile",
              t is not None and all(x["quality"] == "good" and x["ageMs"] < 2500 for x in vals().values()),
              [x["ageMs"] for x in vals().values()])
        check("the poller was not restarted", workers()[1] == w)
        c = config()
        c["connection"]["enabled"] = False
        save(c)
        t = wait(allq("stale"), 20)
        check("DLMS disabled: stale", t is not None, f"{t} s")

        print("\n-- system tags (HMI)")
        s = vals("sys.")
        check("all good", {x["quality"] for x in s.values()} == {"good"} and len(s) == 4,
              {k: (x["quality"], x["value"]) for k, x in s.items()})
        check("plausible", 20 < s["cpu_temp"]["value"] < 95 and abs(s["epoch"]["value"] - time.time()) < 120)
        time.sleep(3)
        check("moving", vals("sys.")["heartbeat"]["raw"] != s["heartbeat"]["raw"])
    finally:
        p2.stop_sim(sim)
        ssh(f"rm -f {CFG} {TAGS}; cp -p /tmp/dt/* /etc/plc/ 2>/dev/null; rm -rf /tmp/dt; "
            "kill -CONT $(pidof dlms-poller) 2>/dev/null; /etc/init.d/dlms-poller restart </dev/null >/dev/null 2>&1")
        print("\n(restored the Pi's settings)")
    print(f"\n{'ALL PASS' if fails == 0 else str(fails) + ' FAILED'}")
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
