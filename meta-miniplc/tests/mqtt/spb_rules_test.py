#!/usr/bin/env python3
"""Sparkplug B publish rules on the PC (design 04 §7.3), the four methods of MQTT JSON: the real mqtt-publisher
against the test broker, the test pool played by pool_tool, read with spb_decode.py.

  spb_rules_test.py PUBLISHER POOL_TOOL MOSQUITTO_BIN_DIR WORKDIR

periodic: an unchanged value is sent again every period; trigger: its tags once on
the edge it wants (none on the other), changed or not; leave / enter a range: its
tags once when the control value leaves, and once when it is back (hysteresis);
births carry only the tags of the enabled rules; the
status file counts each rule; seq without a gap, nothing historical, no sanitizer
reports.
"""
import json
import os
import socket
import struct
import subprocess
import sys
import threading
import time

import spb_decode as d

PUB, TOOL, MQBIN, WORK = sys.argv[1:5]
BROKER = os.path.join(MQBIN, "..", "sbin", "mosquitto")
SUB = os.path.join(MQBIN, "mosquitto_sub")
G, N = "fxg", "edge1"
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


PORT = free_port()
conf = os.path.join(WORK, "spbr-broker.conf")
with open(conf, "w") as f:
    f.write(f"listener {PORT} 127.0.0.1\nallow_anonymous true\n")
broker = subprocess.Popen([BROKER, "-c", conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for _ in range(50):
    try:
        socket.create_connection(("127.0.0.1", PORT), 0.2).close()
        break
    except OSError:
        time.sleep(0.05)

msgs, lock = [], threading.Lock()
sub = subprocess.Popen([SUB, "-h", "127.0.0.1", "-p", str(PORT), "-q", "1", "-t", "spBv1.0/#", "-F", "%t\t%x"],
                       stdout=subprocess.PIPE, text=True)


def rd():
    for line in sub.stdout:
        t, _, x = line.rstrip("\n").partition("\t")
        with lock:
            msgs.append((time.time(), t, bytes.fromhex(x)))


threading.Thread(target=rd, daemon=True).start()

tool = subprocess.Popen([TOOL], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
assert tool.stdout.readline().startswith("ok"), "pool_tool did not start"
plock = threading.Lock()


def pool(cmd):
    with plock:
        tool.stdin.write(cmd + "\n")
        tool.stdin.flush()
        r = tool.stdout.readline().strip()
    if not r.startswith("ok"):
        raise RuntimeError(f"pool_tool {cmd}: {r}")


for c in ("set io.di1 0", "set meter1.voltage " + f32_words(230.5), "set meter1.energy 12345 0", "set meter1.name 0x4241 0 0 0",
          "set modbus1.level 50", "set modbus1.status 7", "set modbus1.temp " + f32_words(21.5), "set plc.arr 1 2 3"):
    pool(c)
run = True


def keeper():                     # meter1.voltage goes stale after 2 s: write the same value again
    while run:
        pool("set meter1.voltage " + f32_words(230.5))
        time.sleep(0.5)


threading.Thread(target=keeper, daemon=True).start()

CFG, STATUS, LOG = (os.path.join(WORK, x) for x in ("spbr.json", "spbr-status.json", "spbr-publisher.log"))
for x in (os.path.join(WORK, "bdseq"),):
    if os.path.exists(x):
        os.remove(x)
with open(CFG, "w") as f:
    json.dump({"enabled": True, "host": "127.0.0.1", "port": PORT, "clientId": "fxspbr", "keepAliveSec": 5, "groupId": G, "edgeNodeId": N,
               "rules": [
                   {"name": "fast", "method": "periodic", "periodSec": 1, "align": False, "data": {"tags": ["modbus1.level"]}},
                   {"name": "trig", "method": "bit", "trigger": {"tag": "io.di1"}, "edge": "rising", "data": {"tags": ["meter1.*"]}},
                   {"name": "off", "enabled": False, "method": "periodic", "periodSec": 1, "data": {"tags": ["*"]}},
                   {"name": "leave", "method": "leave_range", "control": {"tag": "modbus1.temp"}, "low": 0, "high": 30, "data": {"tags": ["plc.*"]}},
                   {"name": "enter", "method": "enter_range", "control": {"tag": "modbus1.temp"}, "low": 0, "high": 30, "hysteresis": 1,
                    "data": {"tags": ["plc.*"]}}]}, f)
env = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=0", UBSAN_OPTIONS="print_stacktrace=1")
pub = subprocess.Popen([PUB, "--sparkplug", "--config", CFG, "--status", STATUS], stderr=open(LOG, "w"), stdout=subprocess.DEVNULL, env=env)


def decoded(kind=None, since=0.0):
    out = []
    with lock:
        got = list(msgs)
    for t, topic, b in got:
        p = topic.split("/")
        if t < since or p[2] == "STATE" or (kind and p[2] != kind):
            continue
        out.append((t, topic, d.decode(b)))
    return out


def wait_for(fn, timeout):
    end = time.time() + timeout
    while time.time() < end:
        r = fn()
        if r:
            return r
        time.sleep(0.05)
    return fn()


print("== births")
db = wait_for(lambda: len(decoded("DBIRTH")) >= 2 and decoded("DBIRTH"), 8) or []
nb = decoded("NBIRTH")
alias = {}
for _, topic, m in nb + db:
    dev = topic.split("/")[4] if len(topic.split("/")) > 4 else ""
    for x in m["metrics"]:
        if "alias" in x:
            alias[x["alias"]] = (dev + "/" if dev else "") + x["name"]
check(len(nb) == 1 and len(db) == 2, "NBIRTH and both DBIRTHs", (len(nb), len(db)))
check(sorted(alias.values()) == ["Node Control/Rebirth", "meter1/energy", "meter1/name", "meter1/voltage", "modbus1/level", "plc/arr/0", "plc/arr/1", "plc/arr/2"],
      "births carry only the tags of the enabled rules (not modbus1.status, nor the trigger and control tags)", sorted(alias.values()))


def data_metrics(since, until=None):
    """[(time, name, value)] of every DATA metric after since."""
    out = []
    for t, topic, m in decoded(since=since):
        if until and t > until:
            continue
        if topic.split("/")[2] not in ("NDATA", "DDATA"):
            continue
        for x in m["metrics"]:
            out.append((t, alias.get(x.get("alias"), "?"), x.get("value"), x.get("is_historical", False)))
    return out


print("== periodic: an unchanged value every period")
t0 = time.time()
time.sleep(5.2)
got = data_metrics(t0)
lv = [v for _, nm, v, _ in got if nm == "modbus1/level"]
check(4 <= len(lv) <= 6 and set(lv) == {50}, "modbus1.level sent every second though unchanged", lv)
check(not [x for x in got if x[1] == "modbus1/status"], "modbus1.status (in no rule) never sent")
check(not [x for x in got if x[1].startswith("meter1/")], "trigger rule quiet without an edge")
check(not [x for x in got if x[1] in ("io/di1", "di1")], "io.di1 (only the trigger, in no rule) not sent")

print("== trigger: its tags once on the rising edge, changed or not")
t1 = time.time()
pool("set modbus1.status 8")                      # in no rule: still never sent
pool("set io.di1 1")
time.sleep(1.2)
got = [x for x in data_metrics(t1) if x[1].startswith("meter1/")]
names = sorted(x[1] for x in got)
check(names == ["meter1/energy", "meter1/name", "meter1/voltage"], "one DDATA meter1 with all its tags", names)
t2 = time.time()
pool("set io.di1 0")
time.sleep(1.5)
check(not [x for x in data_metrics(t2) if x[1].startswith("meter1/")], "falling edge: nothing (rule wants rising)")
check(not [x for x in data_metrics(t1) if x[1] == "modbus1/status"], "a changed tag in no rule: still not sent")

print("== value leaves / enters a range: its tags, changed or not")
plc = lambda t: [x for x in data_metrics(t) if x[1].startswith("plc/")]  # noqa: E731
t5 = time.time()
pool("set modbus1.temp " + f32_words(35.0))       # above 30: leaves
got = wait_for(lambda: plc(t5), 1.5)
check(sorted(x[1] for x in got) == ["plc/arr/0", "plc/arr/1", "plc/arr/2"], "left the range: NDATA with the plc tags (unchanged)", got)
time.sleep(1.2)
t6 = time.time()
pool("set modbus1.temp " + f32_words(30.5))       # inside the hysteresis band: not back yet
time.sleep(1.5)
check(not plc(t6), "30.5 with hysteresis 1: not back inside yet")
t7 = time.time()
pool("set modbus1.temp " + f32_words(25.0))       # back inside 1..29
got = wait_for(lambda: plc(t7), 1.5)
check(len(got) == 3, "came back into the range: the plc tags sent again", got)

print("== status, seq, history")
time.sleep(1.0)                                   # the status file is written every 0.5 s
st = json.load(open(STATUS))
rs = {r["name"]: r for r in st.get("rules", [])}
check(list(rs) == ["fast", "trig", "off", "leave", "enter"], "status: the rules in order", list(rs))
check(rs.get("leave", {}).get("fired") == 1 and rs["leave"]["method"] == "leave_range" and rs["leave"]["metrics"] == 3,
      "status: leave_range once", rs.get("leave"))
check(rs.get("enter", {}).get("fired") == 2 and rs["enter"]["method"] == "enter_range",
      "status: enter_range at start (it started inside) and once back", rs.get("enter"))
check(rs.get("fast", {}).get("fired", 0) >= 8 and rs["fast"]["method"] == "periodic" and rs["fast"]["metrics"] == 1,
      "status: periodic counted", rs.get("fast"))
check(rs.get("trig", {}).get("fired") == 1 and rs["trig"]["metrics"] == 3 and rs["trig"]["method"] == "bit" and rs["trig"]["lastMs"], "status: trigger once, 3 metrics", rs.get("trig"))
check(rs.get("off", {}).get("fired") == 0 and rs["off"]["enabled"] is False and rs["off"]["metrics"] == 0, "status: a rule switched off does nothing",
      rs.get("off"))
seqs = [m.get("seq") for _, topic, m in decoded() if topic.split("/")[2] in ("NBIRTH", "DBIRTH", "NDATA", "DDATA")]
check(seqs == list(range(len(seqs))), f"seq 0..{len(seqs) - 1} without a gap", seqs)
hist = [x[1] for x in data_metrics(0) if x[3]]
check(sorted(hist) in ([], ["plc/arr/0", "plc/arr/1", "plc/arr/2"]),
      "nothing historical, except enter_range's start event if it came before the first connect", hist)

run = False
pub.terminate()
pub.wait(15)
sub.terminate()
broker.terminate()
tool.terminate()
log = open(LOG).read()
check("runtime error" not in log and "AddressSanitizer" not in log and "LeakSanitizer" not in log, "no sanitizer reports")
print(f"spb_rules: {passed} passed, {failed} failed")
sys.exit(1 if failed else 0)
