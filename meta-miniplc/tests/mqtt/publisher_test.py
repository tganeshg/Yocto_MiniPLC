#!/usr/bin/env python3
"""mqtt-publisher end to end on the PC (design 03 step 2): the real publisher
against the test broker, with a test pool played by pool_tool.

Run by run_host_test.sh, which builds everything. Arguments:
  publisher_test.py PUBLISHER POOL_TOOL MOSQUITTO_BIN_DIR WORKDIR

Checks: status and last will, retained meta, periodic messages (aligned, seq,
quality good / stale / bad, strings, arrays, registers), bit triggers on a tag
and a register bit (rising, falling, both), leave_range and enter_range
(limits, once only, start), the once-per-second limit, a republished tag table,
a crashed worker, a clean stop, and no sanitizer reports.
"""
import json
import os
import signal
import socket
import struct
import subprocess
import sys
import threading
import time

PUB, TOOL, MQBIN, WORK = sys.argv[1:5]
BROKER = os.path.join(MQBIN, "..", "sbin", "mosquitto")
SUB = os.path.join(MQBIN, "mosquitto_sub")
BASE = "test/fx"

passed = failed = 0


def check(cond, what, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"  ok   {what}")
    else:
        failed += 1
        print(f"  FAIL {what} {detail}")


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def f32_words(x):
    u = struct.unpack("<I", struct.pack("<f", x))[0]
    return f"{u & 0xFFFF} {u >> 16}"


# ---- broker and subscriber ---------------------------------------------------
PORT = free_port()
conf = os.path.join(WORK, "broker.conf")
with open(conf, "w") as f:
    f.write(f"listener {PORT} 127.0.0.1\nallow_anonymous true\npersistence false\n")
broker = subprocess.Popen([BROKER, "-c", conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(0.5)

msgs = []          # (time, topic, retained, payload)
lock = threading.Lock()


def reader(proc):
    for line in proc.stdout:
        parts = line.rstrip("\n").split("\t", 2)
        if len(parts) != 3:
            continue
        try:
            payload = json.loads(parts[2])
        except ValueError:
            payload = parts[2]
        with lock:
            msgs.append((time.time(), parts[0], parts[1] == "1", payload))


def subscribe():
    p = subprocess.Popen([SUB, "-h", "127.0.0.1", "-p", str(PORT), "-v", "-t", BASE + "/#", "-F", "%t\t%r\t%p"],
                         stdout=subprocess.PIPE, text=True)
    threading.Thread(target=reader, args=(p,), daemon=True).start()
    return p


sub = subscribe()


def mark():
    with lock:
        return len(msgs)


def since(i, topic=None):
    with lock:
        return [m for m in msgs[i:] if topic is None or m[1] == topic]


def wait_for(i, topic, pred=lambda p: True, timeout=5.0):
    end = time.time() + timeout
    while time.time() < end:
        for m in since(i, topic):
            if pred(m[3]):
                return m
        time.sleep(0.05)
    return None


# ---- pool ----------------------------------------------------------------------
tool = subprocess.Popen([TOOL], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
assert tool.stdout.readline().startswith("ok"), "pool_tool did not start"


def pool(cmd):
    tool.stdin.write(cmd + "\n")
    tool.stdin.flush()
    r = tool.stdout.readline().strip()
    if not r.startswith("ok"):
        raise RuntimeError(f"pool_tool {cmd}: {r}")
    return r[3:].split()


SYS_MQT = 62          # MDCU_SYS_MQT_FLAGS, see mdcu_regmap.h


def mqt_regs():
    """FLAGS, CONNECTED, LAST_ERR, RULES, ALIVE, SENT, BUFFERED, DROPPED, LAST_OK, LAST_FIRE"""
    w = list(map(int, pool(f"get {SYS_MQT} 16")))
    u32 = lambda i: w[i] | w[i + 1] << 16
    return {"flags": w[0], "connected": w[1], "err": w[2], "rules": w[3], "alive": u32(4), "sent": u32(6),
            "buffered": w[8], "dropped": u32(10), "last_ok": u32(12), "last_fire": u32(14)}


pool("set io.di1 0")
pool("set meter1.voltage " + f32_words(230.5))
pool("set meter1.energy 12345 0")                     # 1234.5 kWh
pool("set meter1.name 0x4241 0x3231 0 0")             # "AB12"
pool("set modbus1.level 50")
pool("set modbus1.status 0")
pool("set modbus1.temp " + f32_words(21.5))
pool("set plc.arr 1 2 3")
pool("reg 6100 0 0 0")
pool("reg 6200 50")                                   # inside: "back" fires once at start

# ---- publisher -------------------------------------------------------------------
cfg = {
    "enabled": True, "host": "127.0.0.1", "port": PORT, "clientId": "fxtest", "baseTopic": BASE,
    "keepAliveSec": 5,
    "rules": [
        {"name": "energy", "method": "periodic", "periodSec": 1,
         "data": {"tags": ["meter1.*"], "registers": [{"start": 6100, "count": 3}]}},
        {"name": "door", "method": "bit", "trigger": {"tag": "io.di1"}, "edge": "both",
         "data": {"tags": ["io.di1", "plc.arr"]}},
        {"name": "regbit", "method": "bit", "trigger": {"register": 6100, "bit": 2}, "edge": "rising",
         "data": {"tags": ["modbus1.status"]}},
        {"name": "level", "method": "leave_range", "control": {"tag": "modbus1.level"}, "low": 20, "high": 100,
         "data": {"tags": ["modbus1.*"]}},
        {"name": "back", "method": "enter_range", "topic": "alarms/back",
         "control": {"register": 6200, "type": "i16"}, "low": 20, "high": 100,
         "data": {"registers": [{"start": 6200, "count": 1}]}},
        {"name": "floatbit", "method": "bit", "trigger": {"tag": "modbus1.temp"},
         "data": {"tags": ["modbus1.temp"]}},
    ],
}
cfgfile = os.path.join(WORK, "mqtt.json")
with open(cfgfile, "w") as f:
    json.dump(cfg, f)
log = open(os.path.join(WORK, "publisher.log"), "w")
env = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=0", UBSAN_OPTIONS="print_stacktrace=1")
i0 = mark()
STATUS = os.path.join(WORK, "mqtt-status.json")
pub = subprocess.Popen([PUB, "--config", cfgfile, "--status", STATUS], stderr=log, stdout=log, env=env)

print("== connect, status, meta")
st = wait_for(i0, BASE + "/status", lambda p: p.get("online") is True)
check(st is not None and st[3].get("fw"), "status online with fw", st)
meta = wait_for(i0, BASE + "/meta", lambda p: isinstance(p, dict) and "tags" in p)
check(meta is not None, "meta published")
if meta:
    tags = {t["id"]: t for t in meta[3]["tags"]}
    check(tags.get("meter1.voltage", {}).get("unit") == "V" and tags["meter1.voltage"]["type"] == "f32",
          "meta: unit and type of meter1.voltage", tags.get("meter1.voltage"))
    check("modbus1.level" in tags and "plc.arr" in tags and "modbus1.temp" in tags, "meta: every tag a rule uses")
    full = {r["name"]: r.get("fullTopic") for r in meta[3]["rules"]}
    check(full.get("energy") == BASE + "/data/energy" and full.get("back") == BASE + "/alarms/back",
          "meta: full topics", full)
    check("password" not in json.dumps(meta[3]), "meta: no password")

print("== status in the pool and the status file")
time.sleep(1.5)
r = mqt_regs()
check(r["flags"] == 3 and r["connected"] == 1 and r["err"] == 0 and r["rules"] == 6, "flags enabled+connected, 6 rules", r)
check(abs(r["alive"] - time.clock_gettime(time.CLOCK_MONOTONIC)) < 3, "alive is recent", r["alive"])
check(abs(r["last_fire"] - time.time()) < 3, "last fired: now", r["last_fire"])
check(pool("tag mqtt.connected") == ["1", "good"], "tag mqtt.connected: 1, good")
st = json.load(open(STATUS))
check(st["state"] == "connected" and st["broker"] == f"127.0.0.1:{PORT}" and st["clientId"] == "fxtest"
      and st["capacity"] == 1024, "status file: state, broker, client id", {k: st.get(k) for k in ("state", "broker", "clientId")})
check([x["name"] for x in st["rules"]] == ["energy", "door", "regbit", "level", "back", "floatbit"]
      and next(x for x in st["rules"] if x["name"] == "back")["fired"] == 1, "status file: rules with counts",
      [(x["name"], x["fired"]) for x in st["rules"]])

print("== enter_range at start")
back = wait_for(i0, BASE + "/alarms/back", timeout=3)
check(back is not None and back[3]["cause"].get("start") is True and back[3]["cause"]["side"] == "inside",
      "starts inside -> once, start: true", back and back[3]["cause"])
check(back is not None and back[3].get("registers") == [{"start": 6200, "words": [50]}], "register data", back and back[3])

print("== periodic")
i = mark()
time.sleep(4.2)
per = since(i, BASE + "/data/energy")
check(3 <= len(per) <= 5, f"about one per second ({len(per)} in 4.2 s)")
ts = [m[3]["ts"] for m in per]
check(all(t % 1000 < 400 for t in ts), "aligned to whole seconds", [t % 1000 for t in ts])
gaps = [b - a for a, b in zip(ts, ts[1:])]
check(all(900 <= g <= 1100 for g in gaps), "1 s apart", gaps)
seqs = [m[3]["seq"] for m in per]
check(all(b > a for a, b in zip(seqs, seqs[1:])), "seq grows", seqs)
late = subprocess.run([SUB, "-h", "127.0.0.1", "-p", str(PORT), "-t", BASE + "/data/#", "--retained-only", "-W", "1"],
                      capture_output=True, text=True).stdout.strip()
check(late == "", "data is not retained (a new subscriber gets none)", late[:80])
if per:
    p = per[-1][3]
    v = p["values"]
    check(p["cause"] == {"method": "periodic", "periodSec": 1}, "cause periodic", p["cause"])
    check(v["meter1.energy"] == {"v": 1234.5, "q": "good"}, "scaled value, good", v["meter1.energy"])
    check(v["meter1.name"]["v"] == "AB12", "text tag", v["meter1.name"])
    check(p["registers"] == [{"start": 6100, "words": [0, 0, 0]}], "register range", p["registers"])
    check(abs(p["ts"] / 1000 - time.time()) < 3, "ts is now")
    check(set(v) == {"meter1.voltage", "meter1.energy", "meter1.name"}, "group meter1.* expands", sorted(v))

print("== stale and bad")
m = wait_for(i, BASE + "/data/energy", lambda p: p["values"]["meter1.voltage"]["q"] == "stale", timeout=4)
check(m is not None and m[3]["values"]["meter1.voltage"]["v"] == 230.5 and m[3]["values"]["meter1.voltage"]["age"] >= 2000,
      "not updated for 2 s -> stale, last value and age", m and m[3]["values"]["meter1.voltage"])
pool("fail meter1.energy 1")
i = mark()
m = wait_for(i, BASE + "/data/energy", timeout=2.5)
e = m and m[3]["values"]["meter1.energy"]
check(e and e["q"] == "bad" and e["reason"] == "no-connection" and e["v"] == 1234.5, "failed read -> bad, reason, last value", e)
pool("set meter1.energy 12346 0")
pool("set meter1.voltage " + f32_words(231.0))
m = wait_for(mark(), BASE + "/data/energy", timeout=2.5)
check(m and m[3]["values"]["meter1.energy"] == {"v": 1234.6, "q": "good"}, "good again", m and m[3]["values"]["meter1.energy"])

print("== bit trigger on a tag, both edges")
time.sleep(1.1)
i = mark()
pool("set io.di1 1")
d = wait_for(i, BASE + "/data/door", timeout=1.5)
check(d and d[3]["cause"] == {"method": "bit", "trigger": "io.di1", "edge": "rising"}, "0 -> 1: rising", d and d[3]["cause"])
check(d and d[3]["values"]["io.di1"]["v"] is True and d[3]["values"]["plc.arr"]["v"] == [1, 2, 3], "values: bool and array",
      d and d[3]["values"])
time.sleep(1.1)
i = mark()
pool("set io.di1 0")
d = wait_for(i, BASE + "/data/door", timeout=1.5)
check(d and d[3]["cause"]["edge"] == "falling", "1 -> 0: falling", d and d[3]["cause"])

print("== bit trigger on a register bit, rising only")
i = mark()
pool("reg 6100 4")
d = wait_for(i, BASE + "/data/regbit", timeout=1.5)
check(d and d[3]["cause"] == {"method": "bit", "trigger": "R6100", "bit": 2, "edge": "rising"}, "bit 2 set: rising",
      d and d[3]["cause"])
time.sleep(1.1)
i = mark()
pool("reg 6100 0")
time.sleep(1.2)
check(not since(i, BASE + "/data/regbit"), "bit 2 cleared: nothing (rising only)")
pool("reg 6100 1")
time.sleep(0.5)
check(not since(i, BASE + "/data/regbit"), "another bit: nothing")
pool("reg 6100 0")

print("== leave_range")
i = mark()
pool("set modbus1.level 150")
d = wait_for(i, BASE + "/data/level", timeout=1.5)
c = d and d[3]["cause"]
check(c and c["method"] == "leave_range" and c["side"] == "high" and c["value"] == 150 and c["control"] == "modbus1.level",
      "50 -> 150: leaves, side high", c)
raw = next((l for l in [json.dumps(d[3])] if d), "")
check(d and '"low": 20,' in raw and '"value": 150,' in raw, "numbers without float noise", raw[:160])
check(d and d[3]["values"]["modbus1.level"]["v"] == 150, "data shows the new value")
time.sleep(1.1)
i = mark()
pool("set modbus1.level 160")
time.sleep(0.5)
pool("set modbus1.level 5")
time.sleep(0.6)
check(not since(i, BASE + "/data/level"), "stays outside (160, then 5): nothing more")
pool("set modbus1.level 100")
time.sleep(0.6)
check(not since(i, BASE + "/data/level"), "back to 100 (inside): leave does not fire")
i = mark()
pool("set modbus1.level 19")
d = wait_for(i, BASE + "/data/level", timeout=1.5)
check(d and d[3]["cause"]["side"] == "low", "100 -> 19: leaves again, side low", d and d[3]["cause"])

print("== enter_range on a register")
time.sleep(1.1)
i = mark()
pool("reg 6200 5")
time.sleep(0.6)
check(not since(i, BASE + "/alarms/back"), "leaves the range: enter does not fire")
pool("reg 6200 60")
d = wait_for(i, BASE + "/alarms/back", timeout=1.5)
check(d and d[3]["cause"]["side"] == "inside" and "start" not in d[3]["cause"] and d[3]["cause"]["value"] == 60,
      "comes back: fires, no start flag", d and d[3]["cause"])

print("== a float tag as trigger never fires")
check(not since(i0, BASE + "/data/floatbit"), "no floatbit messages")

print("== once per second")
time.sleep(1.5)
i = mark()
t_end = time.time() + 1.0
v = 1
while time.time() < t_end:
    pool(f"set io.di1 {v}")
    v ^= 1
    time.sleep(0.12)
pool("set io.di1 0")
time.sleep(2.0)
dm = since(i, BASE + "/data/door")
sup = sum(m[3]["cause"].get("suppressed", 0) for m in dm)
ts = [m[3]["ts"] for m in dm]
check(2 <= len(dm) <= 4, f"8 edges in 1 s -> {len(dm)} messages")
check(all(b - a >= 950 for a, b in zip(ts, ts[1:])), "at least 1 s apart", ts)
check(sup >= 3, f"the rest counted as suppressed ({sup})")
check(dm and dm[-1][3]["values"]["io.di1"]["v"] is False, "the last message has the final state")

print("== tag table republished")
i = mark()
pool("more")
meta = wait_for(i, BASE + "/meta", lambda p: any(t["id"] == "meter1.current" for t in p["tags"]), timeout=2)
check(meta is not None, "meta sent again with the new tag")
late = subprocess.run([SUB, "-h", "127.0.0.1", "-p", str(PORT), "-t", BASE + "/meta", "-C", "1", "-W", "2"],
                      capture_output=True, text=True).stdout.strip()
check("meter1.current" in late, "a new subscriber gets the new meta (retained)")
m = wait_for(i, BASE + "/data/energy", lambda p: "meter1.current" in p["values"], timeout=2.5)
check(m and m[3]["values"]["meter1.current"] == {"v": None, "q": "waiting"}, "group picks up the new tag (never written)",
      m and m[3]["values"].get("meter1.current"))

print("== counters")
time.sleep(1)
r = mqt_regs()
st = json.load(open(STATUS))
check(r["sent"] >= 20 and abs(r["sent"] - st["sent"]) <= 3 and r["buffered"] == 0 and r["dropped"] == 0,
      "pool: sent counts up, nothing buffered or dropped", r)
check(pool("tag mqtt.sent")[1] == "good" and float(pool("tag mqtt.sent")[0]) >= 20, "tag mqtt.sent", pool("tag mqtt.sent"))
check(abs(r["last_ok"] - time.time()) < 3, "last acknowledged: now")
door = next(x for x in st["rules"] if x["name"] == "door")
check(door["fired"] >= 4 and door["suppressed"] >= 3 and door["lastFiredMs"], "status file: fired and suppressed per rule", door)

print("== crashed worker")
kids = subprocess.run(["pgrep", "-P", str(pub.pid)], capture_output=True, text=True).stdout.split()
check(len(kids) == 1, "one worker under the supervisor", kids)
i = mark()
if kids:
    os.kill(int(kids[0]), signal.SIGKILL)
off = wait_for(i, BASE + "/status", lambda p: p.get("online") is False, timeout=3)
check(off is not None, "broker sends the last will: offline")
on = wait_for(i, BASE + "/status", lambda p: p.get("online") is True, timeout=6)
check(on is not None, "supervisor restarts the worker: online again")
m = wait_for(i, BASE + "/data/energy", timeout=4)
check(m is not None, "and it publishes again")

print("== clean stop")
i = mark()
pub.send_signal(signal.SIGTERM)
try:
    rc = pub.wait(timeout=8)
except subprocess.TimeoutExpired:
    pub.kill()
    rc = None
check(rc == 0, f"stops within 8 s with 0 ({rc})")
off = wait_for(i, BASE + "/status", lambda p: p.get("online") is False, timeout=2)
check(off is not None, "publishes offline itself")
late = subprocess.run([SUB, "-h", "127.0.0.1", "-p", str(PORT), "-t", BASE + "/status", "-C", "1", "-W", "2"],
                      capture_output=True, text=True).stdout.strip()
check(late == '{"online":false}', "a new subscriber sees offline (retained)", late)
r = mqt_regs()
check(r["alive"] == 0 and r["flags"] == 0 and not os.path.exists(STATUS), "stopped: alive 0, flags 0, no status file", r)

print("== MQTT off")
with open(cfgfile, "w") as f:
    json.dump({"enabled": False}, f)
p = subprocess.Popen([PUB, "--config", cfgfile, "--status", STATUS], stderr=subprocess.DEVNULL)
time.sleep(1.5)
r = mqt_regs()
st = json.load(open(STATUS)) if os.path.exists(STATUS) else {}
check(r["flags"] == 0 and r["alive"] > 0 and st.get("state") == "off", "off: alive, flags 0, state off", (r, st))
check(pool("tag mqtt.connected") == ["0", "good"], "tag mqtt.connected: 0, good")
p.terminate()
p.wait(8)

log.close()
text = open(os.path.join(WORK, "publisher.log")).read()
check("runtime error" not in text and "AddressSanitizer" not in text and "LeakSanitizer" not in text,
      "no sanitizer reports", text[-800:])

tool.stdin.write("quit\n")
tool.stdin.flush()
sub.terminate()
broker.terminate()
print(f"publisher: {passed} passed, {failed} failed")
if failed:
    print("--- publisher log ---\n" + text[-3000:])
sys.exit(1 if failed else 0)
