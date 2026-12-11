#!/usr/bin/env python3
"""MQTT end to end on the Pi (design 03 step 9).

The Modbus simulator on this PC feeds modbus1.a/B/C; a PLC program turns A > 100
into the bit plc.trig; the installed mqtt-publisher sends to a test broker on this
PC. Checks all four methods with real values, then faults:

  - periodic: once a second, values and quality as the device has them
  - bit: rising edge of plc.trig (from the PLC), not on the falling edge
  - leave_range / enter_range on modbus1.b (10..50), including the start message,
    and no second message for a jump from high straight to low
  - broker stopped while events happen: buffered, then sent in order, no seq gap,
    nothing twice
  - Modbus device gone: periodic values turn bad, come back good
  - publisher worker killed: restarted by its supervisor, messages continue

All of /etc/plc is saved first and put back afterwards (PLC, Modbus, MQTT).
Env: PI_IP (default 10.42.0.252), HOST_IP (this PC as the Pi sees it),
SIM_PORT (5021), MQTT_TEST_PORT (1886).
"""
import json
import os
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "modbus"))
import modbus_sim as ms  # noqa: E402

PI = os.environ.get("PI_IP", "10.42.0.252")
API = f"http://{PI}/api"
SIM_PORT = int(os.environ.get("SIM_PORT", "5021"))
PORT = int(os.environ.get("MQTT_TEST_PORT", "1886"))
MQ = os.path.abspath(os.path.join(HERE, "..", "..", "..", "build", "tmp", "sysroots-components", "x86_64",
                                  "mosquitto-native", "usr"))
SSH = ["ssh", "-o", "UserKnownHostsFile=/tmp/known_hosts_pi", "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes",
       f"root@{PI}"]
BASE = "fxe2e"
passed = failed = 0


def check(cond, what, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"  ok   {what}")
    else:
        failed += 1
        print(f"  FAIL {what} {detail}")


def ssh(cmd, timeout=60):
    return subprocess.run(SSH + [cmd], capture_output=True, text=True, timeout=timeout).stdout


def call(method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(API + path, data=data, method=method, headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            raw = r.read()
            return r.status, json.loads(raw) if raw else None
    except urllib.error.HTTPError as e:
        raw = e.read()
        try:
            return e.code, json.loads(raw)
        except ValueError:
            return e.code, raw.decode(errors="replace")


def wait(fn, sec):
    end = time.time() + sec
    while time.time() < end:
        try:
            v = fn()
            if v:
                return v
        except (OSError, KeyError, ValueError, TypeError):
            pass
        time.sleep(0.25)
    return None


def mq_status():
    return call("GET", "/config/mqtt/status")[1]


def tag(i):
    for t in call("GET", "/tags/values?prefix=" + i)[1]["tags"]:
        if t["id"] == i:
            return t
    return {}


HOST = os.environ.get("HOST_IP") or ssh("echo $SSH_CLIENT").split()[0]

# ---- broker and subscriber on this PC ------------------------------------------------
conf = f"/tmp/mqtt-e2e-broker-{os.getpid()}.conf"
with open(conf, "w") as f:
    f.write(f"listener {PORT} 0.0.0.0\nallow_anonymous true\npersistence false\n")
broker = sub = None
msgs = []                       # (arrival time, topic, payload dict or text)
lock = threading.Lock()


def broker_start():
    global broker
    broker = subprocess.Popen([MQ + "/sbin/mosquitto", "-c", conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if not wait(lambda: socket.create_connection(("127.0.0.1", PORT), 0.2).close() or True, 5):
        sys.exit("the test broker did not start")


def subscribe():
    global sub
    sub = subprocess.Popen([MQ + "/bin/mosquitto_sub", "-h", "127.0.0.1", "-p", str(PORT), "-t", f"{BASE}/#", "-v", "-q", "1"],
                           stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    p = sub

    def rd():
        for line in p.stdout:
            topic, _, body = line.rstrip("\n").partition(" ")
            try:
                body = json.loads(body)
            except ValueError:
                pass
            with lock:
                msgs.append((time.time(), topic, body))
    threading.Thread(target=rd, daemon=True).start()
    time.sleep(0.3)


def since(i0, rule=None):
    with lock:
        out = [m for m in msgs[i0:] if m[1].startswith(f"{BASE}/data/")]
    return [m[2] for m in out if rule is None or m[1] == f"{BASE}/data/{rule}"]


def mark():
    with lock:
        return len(msgs)


# ---- settings --------------------------------------------------------------------------
def rd(name, addr, pool):
    return {"name": name, "enabled": True, "unitId": 1, "fn": "holding", "address": addr, "dataType": "uint16", "quantity": 1,
            "wordOrder": "ABCD", "multiplier": 1, "poolAddress": pool}


MODBUS = {"connection": {"enabled": True, "transport": "tcp", "ip": HOST, "port": SIM_PORT, "pollMs": 200},
          "reads": [rd("a", 0, 7000), rd("b", 1, 7001), rd("c", 2, 7002)]}
PLC = {"cycleMs": 10, "globals": [{"name": "trig", "type": "BOOL", "kind": "local"}], "blocks": [], "tests": [], "inputs": {},
       "outputs": {"hold": [False] * 4},
       "programs": [{"name": "T_ST", "lang": "ST", "every": 1, "enabled": True, "vars": [], "source": "trig := modbus1.a > 100;"}]}
RANGE = {"control": {"tag": "modbus1.b"}, "low": 10, "high": 50, "hysteresis": 0, "data": {"tags": ["modbus1.b"]}}
MQTT = {"enabled": True, "host": HOST, "port": PORT, "clientId": "fxe2e-pi", "baseTopic": BASE, "keepAliveSec": 5, "qos": 1,
        "rules": [
            {"name": "per", "method": "periodic", "periodSec": 1, "data": {"tags": ["modbus1.*"]}},
            {"name": "trig", "method": "bit", "trigger": {"tag": "plc.trig"}, "edge": "rising",
             "data": {"tags": ["modbus1.a", "plc.trig"]}},
            dict(RANGE, name="hi", method="leave_range"),
            dict(RANGE, name="back", method="enter_range"),
        ]}


def main():
    print(f"== MQTT end to end, Pi {PI}: device {HOST}:{SIM_PORT}, broker {HOST}:{PORT}")
    ssh("rm -rf /tmp/mqe2e; mkdir -p /tmp/mqe2e; cp -a /etc/plc/. /tmp/mqe2e/")
    sim = ms.Sim(SIM_PORT)
    u = sim.units[1]
    u.put(0, [10, 30, 7])
    try:
        sim.start()
        broker_start()
        subscribe()

        print("== set up: Modbus, PLC program, MQTT")
        st, r = call("POST", "/config/modbus/master", MODBUS)
        check(st == 204, "Modbus settings saved", (st, r))
        check(wait(lambda: tag("modbus1.a").get("value") == 10 and tag("modbus1.a")["quality"] == "good", 15),
              "modbus1.a = 10 from the simulator", tag("modbus1.a"))
        call("POST", "/plc/stop")
        st, d = call("GET", "/plc/project")
        st, r = call("POST", "/plc/project", {"rev": d["rev"], "project": PLC})
        st, r = call("POST", "/plc/apply", {"rev": r["rev"], "comment": "mqtt e2e"})
        check(st == 200 and r.get("applied"), "PLC program applied", r)
        check(call("POST", "/plc/run")[0] == 204 and wait(lambda: call("GET", "/plc/status")[1]["state"] == "run", 5), "PLC runs")
        check(wait(lambda: tag("plc.trig").get("value") is False, 5), "plc.trig false", tag("plc.trig"))
        i0 = mark()
        st, r = call("POST", "/config/mqtt", MQTT)
        check(st == 200, "MQTT settings saved", (st, r))
        if failed:
            raise SystemExit("set up failed, not going on")
        check(wait(lambda: mq_status()["state"] == "connected" and mq_status()["running"], 20), "publisher connected",
              mq_status())

        print("== periodic")
        time.sleep(4.5)
        per = since(i0, "per")
        check(3 <= len(per) <= 6, f"about one a second ({len(per)} in 4.5 s)")
        v = per[-1]["values"] if per else {}
        check(v.get("modbus1.a") == {"v": 10, "q": "good"} and v.get("modbus1.b", {}).get("v") == 30
              and v.get("modbus1.c", {}).get("v") == 7, "values as the device has them", v)
        check(per and per[-1]["cause"] == {"method": "periodic", "periodSec": 1} and isinstance(per[-1]["ts"], int), "cause and ts",
              per[-1:])
        back = since(i0, "back")
        check(len(back) == 1 and back[0]["cause"].get("side") == "inside" and back[0]["cause"].get("start") is True,
              "enter_range: one start message (B already inside)", back)
        check(since(i0, "hi") == [] and since(i0, "trig") == [], "nothing from leave_range and bit at start")

        print("== bit from the PLC")
        i1 = mark()
        u.put(0, [150])
        t0 = time.time()
        got = wait(lambda: since(i1, "trig"), 5)
        check(got and got[0]["cause"] == {"method": "bit", "trigger": "plc.trig", "edge": "rising"}
              and got[0]["values"]["plc.trig"]["v"] is True and got[0]["values"]["modbus1.a"]["v"] == 150,
              f"A = 150: plc.trig rises, one message ({(time.time() - t0) * 1000:.0f} ms)", got)
        u.put(0, [10])
        time.sleep(2)
        check(len(since(i1, "trig")) == 1, "A back to 10: no message on the falling edge", since(i1, "trig"))

        print("== ranges")
        i2 = mark()
        u.put(1, [80])
        got = wait(lambda: since(i2, "hi"), 5)
        c = got[0]["cause"] if got else {}
        check(c.get("method") == "leave_range" and c.get("side") == "high" and c.get("value") == 80 and c.get("high") == 50,
              "B = 80: leave_range, side high", c)
        u.put(1, [5])
        time.sleep(2)
        check(len(since(i2, "hi")) == 1, "B = 5: straight from high to low is still outside, no message (§6.3)",
              since(i2, "hi"))
        u.put(1, [30])
        got = wait(lambda: since(i2, "back"), 5)
        check(got and got[0]["cause"].get("side") == "inside" and got[0]["values"]["modbus1.b"]["v"] == 30, "B = 30: enter_range",
              got and got[0]["cause"])
        time.sleep(1.5)
        check(len(since(i2, "back")) == 1 and len(since(i2, "hi")) == 1, "each once")

        print("== broker stopped while events happen")
        with lock:
            last_seq = max(m[2]["seq"] for m in msgs if isinstance(m[2], dict) and "seq" in m[2])
        broker.terminate()
        broker.wait(5)
        sub.terminate()
        check(wait(lambda: mq_status()["state"] == "error", 15), "state error", mq_status())
        u.put(0, [150])
        time.sleep(0.8)
        u.put(1, [80])
        time.sleep(0.8)
        u.put(1, [30])
        time.sleep(0.8)
        u.put(0, [10])
        time.sleep(3)
        s = mq_status()
        check(s["buffered"] >= 6, f"waiting in the buffer ({s['buffered']})", s)
        i3 = mark()
        broker_start()
        subscribe()
        check(wait(lambda: mq_status()["state"] == "connected", 70), "reconnects", mq_status())
        check(wait(lambda: mq_status()["buffered"] == 0, 15), "backlog sent", mq_status())
        time.sleep(1.5)
        after = since(i3)
        seqs = [m["seq"] for m in after]
        check(seqs and seqs[0] == last_seq + 1 and sorted(set(seqs)) == list(range(seqs[0], max(seqs) + 1)),
              f"no message lost: seq {last_seq} then {seqs[:1]}..{seqs[-1:]}, no gap", seqs[:20])
        check(len(seqs) == len(set(seqs)), "nothing sent twice", seqs[:20])
        ev = [m["rule"] for m in after if m["rule"] != "per"]
        check(ev[:3] == ["trig", "hi", "back"], "events in the order they happened", ev)
        tss = [m["ts"] for m in after]
        check(tss == sorted(tss), "timestamps from when they happened, oldest first")

        print("== Modbus device gone")
        sim.stop()
        i4 = mark()
        got = wait(lambda: [m for m in since(i4, "per") if m["values"]["modbus1.a"]["q"] != "good"], 20)
        check(got, "periodic values turn bad", got and got[0]["values"]["modbus1.a"])
        check(got and got[-1]["values"]["modbus1.a"]["v"] == 10, "keeping the last value", got and got[-1]["values"]["modbus1.a"])
        n_back = len(since(i4, "back")) + len(since(i4, "hi"))
        sim.start()
        i5 = mark()
        check(wait(lambda: [m for m in since(i5, "per") if m["values"]["modbus1.a"]["q"] == "good"], 20), "good again")
        time.sleep(1.5)
        check(len(since(i4, "back")) + len(since(i4, "hi")) == n_back == 0, "a gap is not a range event")

        print("== publisher worker killed")
        sup = ssh("cat /run/mqtt-publisher.pid 2>/dev/null").strip()
        worker = next((p for p in ssh("pidof mqtt-publisher").split() if p != sup), None)
        check(sup and worker, "supervisor and worker", (sup, worker))
        ssh(f"kill -9 {worker}")
        i6 = mark()
        check(wait(lambda: len(since(i6, "per")) >= 2, 20), "messages continue after the restart")
        new = next((p for p in ssh("pidof mqtt-publisher").split() if p != sup), None)
        check(new and new != worker and ssh("cat /run/mqtt-publisher.pid").strip() == sup, "new worker, same supervisor",
              (worker, new))

        print("== the PLC cycle stayed on time")
        s = call("GET", "/plc/status")[1]
        check(s["state"] == "run" and s["missed"] == 0 and s["lateMaxUs"] <= 1000 and s["crashes"] == 0,
              f"PLC still running: no missed cycle, start at most {s['lateMaxUs']} us late",
              {k: s.get(k) for k in ("state", "missed", "lateMaxUs", "scanMaxUs", "crashes")})
    finally:
        sim.stop()
        call("POST", "/plc/stop")
        ssh("/etc/init.d/plc-runtime stop >/dev/null 2>&1; rm -rf /etc/plc; mkdir /etc/plc; cp -a /tmp/mqe2e/. /etc/plc/; "
            "rm -rf /tmp/mqe2e; /etc/init.d/plc-firmware restart >/dev/null 2>&1; sleep 2; "
            "/etc/init.d/plc-runtime start >/dev/null 2>&1; /etc/init.d/modbus-poller restart >/dev/null 2>&1; "
            "/etc/init.d/mqtt-publisher restart >/dev/null 2>&1", timeout=90)
        print("(put the device's settings back)")
        if sub:
            sub.terminate()
        if broker and broker.poll() is None:
            broker.terminate()
        os.remove(conf)
    print(f"mqtt e2e: {passed} passed, {failed} failed")
    print("ALL PASS" if not failed else "FAILED")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
