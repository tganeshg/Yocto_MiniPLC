#!/usr/bin/env python3
"""Sparkplug B on the PC (design 04 steps 3 to 7): the real mqtt-publisher against
the test broker, with the test pool played by pool_tool, read with spb_decode.py
(a separate decoder, no library).

  spb_test.py PUBLISHER POOL_TOOL MOSQUITTO_BIN_DIR WORKDIR

3 session: NBIRTH / DBIRTH (types, values, units, Documentation, Quality, aliases,
  seq, bdSeq), the bdSeq file, NDEATH as the will (kill -9) and on a clean stop.
4 by exception: alias-only DATA, no datatype, the min interval (latest wins),
  deadband, quality bad / back / stale.
5 rebirth on NCMD (by name, by alias, at most once per 5 s), other commands
  ignored, a new tag -> new births, a removed device -> DDEATH.
6 outage: births first, then the backlog marked historical with its own
  timestamps, seq at send time, live DATA after; a tag change drops the backlog.
7 primary host: no births until STATE online (3.0 JSON and 2.2 text), NDEATH and
  reconnect when it goes offline.
Two services: JSON and Sparkplug each to their own broker at the same time; the
JSON broker down or a save (restart) on either side leaves the other connected,
with its buffered messages. And no sanitizer reports.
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

import spb_decode as d

PUB, TOOL, MQBIN, WORK = sys.argv[1:5]
BROKER = os.path.join(MQBIN, "..", "sbin", "mosquitto")
SUB = os.path.join(MQBIN, "mosquitto_sub")
PUBCMD = os.path.join(MQBIN, "mosquitto_pub")
G, N = "fxg", "edge1"
T = f"spBv1.0/{G}"
BDSEQ = os.path.join(WORK, "bdseq")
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


# ---- broker (keeps the subscriber's session over a restart, QoS 0 too) --------------
PORT = free_port()
DB = os.path.join(WORK, "spb-db")
os.makedirs(DB, exist_ok=True)
for f in os.listdir(DB):
    os.remove(os.path.join(DB, f))
conf = os.path.join(WORK, "spb-broker.conf")
with open(conf, "w") as f:
    f.write(f"listener {PORT} 127.0.0.1\nallow_anonymous true\npersistence true\npersistence_location {DB}/\n"
            "autosave_interval 1\nautosave_on_changes true\nqueue_qos0_messages true\nmax_queued_messages 5000\n")
broker = None


def broker_start():
    global broker
    broker = subprocess.Popen([BROKER, "-c", conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", PORT), 0.2).close()
            return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("broker did not start")


def broker_stop(sig=signal.SIGTERM):
    broker.send_signal(sig)
    broker.wait(10)


msgs = []          # (time, topic, payload bytes)
lock = threading.Lock()


def subscribe():
    p = subprocess.Popen([SUB, "-h", "127.0.0.1", "-p", str(PORT), "-c", "-i", "fxspbsub", "-q", "1", "-t", "spBv1.0/#",
                          "-t", "fxjson/#", "-F", "%t\t%x"], stdout=subprocess.PIPE, text=True)

    def rd():
        for line in p.stdout:
            t, _, x = line.rstrip("\n").partition("\t")
            with lock:
                msgs.append((time.time(), t, bytes.fromhex(x)))
    threading.Thread(target=rd, daemon=True).start()
    return p


def mark():
    with lock:
        return len(msgs)


def since(i, kind=None):
    """[(time, topic, decoded)] of Sparkplug messages; kind e.g. 'NBIRTH', 'DDATA'."""
    out = []
    with lock:
        got = msgs[i:]
    for t, topic, b in got:
        parts = topic.split("/")
        if parts[0] != "spBv1.0" or len(parts) < 4:
            continue
        if kind and parts[2] != kind:
            continue
        out.append((t, topic, d.decode(b) if parts[2] != "STATE" else b))
    return out


def wait(i, kind, count=1, timeout=8.0, topic=None):
    end = time.time() + timeout
    while time.time() < end:
        got = [m for m in since(i, kind) if topic is None or m[1] == topic]
        if len(got) >= count:
            return got
        time.sleep(0.05)
    return [m for m in since(i, kind) if topic is None or m[1] == topic]


def send(topic, payload, retain=False):
    path = os.path.join(WORK, "spb-pub.bin")
    with open(path, "wb") as f:
        f.write(payload)
    subprocess.run([PUBCMD, "-h", "127.0.0.1", "-p", str(PORT), "-t", topic, "-f", path] + (["-r"] if retain else []),
                   check=True)


# ---- pool --------------------------------------------------------------------------
tool = subprocess.Popen([TOOL], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
assert tool.stdout.readline().startswith("ok"), "pool_tool did not start"


pool_lock = threading.Lock()


def pool(cmd):
    with pool_lock:
        tool.stdin.write(cmd + "\n")
        tool.stdin.flush()
        r = tool.stdout.readline().strip()
    if not r.startswith("ok"):
        raise RuntimeError(f"pool_tool {cmd}: {r}")
    return r[3:].split()


def spb_regs():
    w = list(map(int, pool("get 80 15")))
    return {"flags": w[0], "connected": w[1], "err": w[2], "metrics": w[3], "devices": w[4], "bdseq": w[5],
            "sent": w[6] | w[7] << 16, "buffered": w[8], "dropped": w[10] | w[11] << 16, "rebirths": w[14]}


def set_values():
    pool("set io.di1 0")
    pool("set meter1.voltage " + f32_words(230.5))
    pool("set meter1.energy 12345 0")                 # x 0.1 -> 1234.5 kWh, Double
    pool("set meter1.name 0x4241 0x3231 0 0")         # "AB12"
    pool("set modbus1.level 50")
    pool("set modbus1.status 7")
    pool("set modbus1.temp " + f32_words(21.5))
    pool("set plc.arr 1 2 3")


set_values()
keep = {"voltage": 230.5}     # meter1.voltage goes stale after 2 s: written again every 0.5 s


def keeper():
    while True:
        v = keep.get("voltage")
        if v is not None:
            pool("set meter1.voltage " + f32_words(v))
        time.sleep(0.5)


threading.Thread(target=keeper, daemon=True).start()

# ---- publisher -----------------------------------------------------------------------
CFG = os.path.join(WORK, "spb-mqtt.json")
STATUS = os.path.join(WORK, "spb-status.json")
LOG = os.path.join(WORK, "spb-publisher.log")
env = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=0", UBSAN_OPTIONS="print_stacktrace=1")
pub = None


def config(**spb):
    return dict({"enabled": True, "host": "127.0.0.1", "port": PORT, "clientId": "fxspb", "keepAliveSec": 5,
                 "groupId": G, "edgeNodeId": N, "minIntervalMs": 500, "deadbands": {"modbus1.temp": 1.0}}, **spb)


def start(cfg):
    global pub
    with open(CFG, "w") as f:
        json.dump(cfg, f)
    pub = subprocess.Popen([PUB, "--sparkplug", "--config", CFG, "--status", STATUS], stderr=open(LOG, "a"), stdout=subprocess.DEVNULL,
                           env=env)


def stop(sig=signal.SIGTERM):
    pub.send_signal(sig)
    pub.wait(15)


def status():
    for _ in range(20):
        try:
            with open(STATUS) as f:
                return json.load(f)
        except (OSError, ValueError):
            time.sleep(0.1)
    return {}


def wait_state(want, timeout=3.0):
    end = time.time() + timeout
    while time.time() < end:
        st = status()
        if st.get("state") == want:
            return st
        time.sleep(0.1)
    return status()


def by_name(p):
    return {m.get("name"): m for m in p["metrics"]}


def props(m):
    return {k: v["value"] for k, v in m.get("properties", {}).items()}


def signed(v, dt):
    bits = {1: 8, 2: 16, 3: 32}.get(dt)
    return v - (1 << 32) if bits and v >= 1 << 31 else v


if os.path.exists(BDSEQ):
    os.remove(BDSEQ)
broker_start()
sub = subscribe()
time.sleep(0.3)

print("== step 3: births")
i0 = mark()
start(config())
nb = wait(i0, "NBIRTH")
db = wait(i0, "DBIRTH", 2)
check(len(nb) == 1 and nb[0][1] == f"{T}/NBIRTH/{N}", "NBIRTH on spBv1.0/fxg/NBIRTH/edge1", [m[1] for m in nb])
NB = nb[0][2] if nb else {"metrics": []}
m = by_name(NB)
check(NB.get("seq") == 0 and NB.get("timestamp", 0) > 1.7e12, "NBIRTH seq 0, timestamp", (NB.get("seq"), NB.get("timestamp")))
check(m.get("bdSeq", {}).get("value") == 0 and m["bdSeq"]["datatype"] == 8 and "alias" not in m["bdSeq"],
      "bdSeq 0 (UInt64, first connect, no file before)", m.get("bdSeq"))
rb = m.get("Node Control/Rebirth", {})
check(rb.get("value") is False and rb.get("datatype") == 11 and rb.get("alias") == 1, "Node Control/Rebirth false, alias 1", rb)
node_names = sorted(k for k in m if k not in ("bdSeq", "Node Control/Rebirth"))
check(node_names == ["io/di1", "plc/arr/0", "plc/arr/1", "plc/arr/2"], "node metrics: io and plc, arrays split", node_names)
check(m["io/di1"]["datatype"] == 11 and m["io/di1"]["value"] is False and props(m["io/di1"]) == {"Quality": 192},
      "io/di1 Boolean false, Quality 192", m["io/di1"])
check([m[f"plc/arr/{k}"]["value"] for k in range(3)] == [1, 2, 3] and m["plc/arr/0"]["datatype"] == 6, "plc/arr UInt16 1 2 3")
check(not any(k.startswith("mqtt") for k in m), "no mqtt.* metrics")
check(all(x.get("timestamp", 0) > 1.7e12 for x in NB["metrics"] if x["name"] != "bdSeq"), "metric timestamps")
check([x[1] for x in db] == [f"{T}/DBIRTH/{N}/meter1", f"{T}/DBIRTH/{N}/modbus1"], "DBIRTH meter1, then modbus1",
      [x[1] for x in db])
D = {x[1].rsplit("/", 1)[1]: x[2] for x in db}
check([D.get("meter1", {}).get("seq"), D.get("modbus1", {}).get("seq")] == [1, 2], "DBIRTH seq 1 and 2")
mm = by_name(D.get("meter1", {"metrics": []}))
v = mm.get("voltage", {})
check(v.get("datatype") == 9 and v.get("value") == 230.5 and props(v) == {"engUnit": "V", "Quality": 192, "Documentation": "Voltage L1"},
      "meter1 voltage Float 230.5, V, Quality, Documentation from the label", v)
e = mm.get("energy", {})
check(e.get("datatype") == 10 and abs(e.get("value", 0) - 1234.5) < 1e-9 and props(e).get("engUnit") == "kWh",
      "energy scaled x0.1: Double 1234.5 kWh", e)
check(mm.get("name", {}).get("datatype") == 12 and mm["name"].get("value") == "AB12", "name String AB12", mm.get("name"))
mb = by_name(D.get("modbus1", {"metrics": []}))
check(mb.get("level", {}).get("datatype") == 2 and mb["level"].get("value") == 50, "modbus1 level Int16 50", mb.get("level"))
check(mb.get("status", {}).get("datatype") == 6 and mb["status"].get("value") == 7, "status UInt16 7")
check(mb.get("temp", {}).get("datatype") == 9 and mb["temp"].get("value") == 21.5 and props(mb["temp"]).get("engUnit") == "C",
      "temp Float 21.5 C")
aliases = [x["alias"] for x in NB["metrics"] + [y for p in D.values() for y in p["metrics"]] if "alias" in x]
check(len(aliases) == 11 and len(set(aliases)) == 11, "11 aliases, all different", aliases)
ALIAS = {}
for dev, p in [("", NB)] + list(D.items()):
    for x in p["metrics"]:
        if "alias" in x:
            ALIAS[x["alias"]] = (dev, x["name"], x["datatype"])
time.sleep(0.6)
st = status()
sp = st
check(sp.get("state") == "online" and sp.get("bdSeq") == 0 and sp.get("metrics") == 10 and sp.get("devices") == 2
      and sp.get("clientId") == "fxspb" and "rules" not in st, "status file: online, bdSeq 0, 10 metrics, 2 devices",
      sp)
rg = spb_regs()
check(rg["flags"] & 3 == 3 and rg["connected"] == 1 and rg["metrics"] == 10 and rg["devices"] == 2 and rg["bdseq"] == 0,
      "pool SYS+80..: enabled, connected, 10 metrics, 2 devices", rg)
check(open(BDSEQ).read().strip() == "0", "bdSeq file says 0")

print("== step 4: by exception")
i1 = mark()
time.sleep(1.2)
check(not since(i1, "NDATA") and not since(i1, "DDATA"), "nothing changes: no DATA")
pool("set modbus1.level 60")
dd = wait(i1, "DDATA")
p = dd[0][2] if dd else {"metrics": []}
lv = p["metrics"][0] if p["metrics"] else {}
check(len(dd) == 1 and dd[0][1] == f"{T}/DDATA/{N}/modbus1" and len(p["metrics"]) == 1, "one DDATA for modbus1 with one metric",
      [x[1] for x in dd])
check("name" not in lv and ALIAS.get(lv.get("alias"), ("", ""))[1] == "level" and "datatype" not in lv and lv.get("value") == 60,
      "alias only, no datatype, value 60", lv)
check("properties" not in lv and lv.get("timestamp", 0) > 1.7e12, "no properties while good, timestamp")
check(p.get("seq") == 3, "seq 3 (after NBIRTH 0, DBIRTH 1 and 2)", p.get("seq"))
i2 = mark()
pool("set io.di1 1")
nd = wait(i2, "NDATA")
check(len(nd) == 1 and nd[0][2]["metrics"][0].get("value") is True and nd[0][2].get("seq") == 4, "io.di1 -> NDATA true, seq 4",
      nd and nd[0][2])
time.sleep(0.6)
i3 = mark()
for k in (61, 62, 63):
    pool(f"set modbus1.level {k}")
    time.sleep(0.03)
time.sleep(0.05)
pool("set modbus1.level 64")
time.sleep(1.3)
vals = [x[2]["metrics"][0]["value"] for x in since(i3, "DDATA")]
check(vals and vals[-1] == 64 and len(vals) <= 2, f"four changes within 0.2 s: {len(vals)} DDATA, the latest wins ({vals})")
i4 = mark()
pool("set modbus1.temp " + f32_words(22.0))
time.sleep(1.0)
check(not since(i4, "DDATA"), "temp 21.5 -> 22.0 within the deadband 1.0: nothing")
pool("set modbus1.temp " + f32_words(23.0))
dd = wait(i4, "DDATA")
check(dd and dd[0][2]["metrics"][0].get("value") == 23.0, "temp 23.0 (1.5 from what the host has): sent", dd and dd[0][2])
time.sleep(0.6)
i5 = mark()
pool("fail modbus1.level 1")
dd = wait(i5, "DDATA")
x = dd[0][2]["metrics"][0] if dd else {}
check(x.get("value") == 64 and props(x) == {"Quality": 0}, "level fails: Quality 0 with the last value", x)
time.sleep(1.2)
pool("fail modbus1.level 1")
time.sleep(0.8)
check(len(since(i5, "DDATA")) == 1, "still bad: not sent again")
i6 = mark()
pool("set modbus1.level 80")
dd = wait(i6, "DDATA")
x = dd[0][2]["metrics"][0] if dd else {}
check(x.get("value") == 80 and props(x) == {"Quality": 192}, "good again: value 80, Quality 192", x)
i7 = mark()
keep["voltage"] = None
time.sleep(0.6)
pool("set meter1.voltage " + f32_words(231.0))
time.sleep(2.6)                                     # voltage stale_ms 2000
got = [y for z in since(i7, "DDATA") for y in z[2]["metrics"]]
check(len(got) == 2 and got[0].get("value") == 231.0 and props(got[1]) == {"Quality": 0} and got[1].get("value") == 231.0,
      "voltage 231.0, then stale after 2 s: Quality 0 (stale is sent as bad, §6)", got)
seqs = [z[2].get("seq") for z in since(i0) if z[1].split("/")[2] in ("NBIRTH", "DBIRTH", "NDATA", "DDATA")]
check(seqs == list(range(len(seqs))), f"seq 0..{len(seqs) - 1} without a gap", seqs)

print("== step 5: rebirth, commands, tag list changes")
keep["voltage"] = 231.0
time.sleep(1.0)
i8 = mark()
t0 = time.time()
send(f"{T}/NCMD/{N}", d.ncmd_rebirth())
nb = wait(i8, "NBIRTH")
db = wait(i8, "DBIRTH", 2)
check(len(nb) == 1 and nb[0][2]["seq"] == 0 and by_name(nb[0][2])["bdSeq"]["value"] == 0 and len(db) == 2,
      "NCMD rebirth: NBIRTH seq 0, same bdSeq, both DBIRTHs", [x[1] for x in nb + db])
check(nb and by_name(nb[0][2])["io/di1"]["value"] is True, "births carry the values now (io/di1 true)")
send(f"{T}/NCMD/{N}", d.ncmd_rebirth(alias=1))
nb2 = wait(i8, "NBIRTH", 2, timeout=8)
check(len(nb2) == 2 and nb2[1][0] - nb[0][0] >= 4.8, f"second request by alias: obeyed, {nb2[1][0] - nb[0][0]:.1f} s after the first"
      if len(nb2) == 2 else "second rebirth", len(nb2))
time.sleep(5.2)
i9 = mark()
send(f"{T}/NCMD/{N}", d.ncmd([("Node Control/Reboot", None, 11, True)]))
send(f"{T}/NCMD/{N}", d.ncmd_rebirth(value=False))
send(f"{T}/NCMD/{N}", b"\xff\xff")
time.sleep(1.5)
check(not since(i9, "NBIRTH"), "Reboot, rebirth=false, garbage: no births")
log = open(LOG).read()
check("NCMD Node Control/Reboot ignored" in log and "not a Sparkplug payload" in log, "and logged")
check(status()["rebirths"] == 2 and spb_regs()["rebirths"] == 2, "2 rebirths counted")
i10 = mark()
pool("more")                                        # + meter1.current
nb = wait(i10, "NBIRTH")
db = wait(i10, "DBIRTH", 2)
mm = by_name(db[0][2]) if db else {}
check(len(nb) == 1 and "current" in mm and mm["current"]["alias"] == 12, "new tag: new births, meter1 current (alias 12)",
      sorted(mm))
i11 = mark()
pool("drop")                                        # modbus1 gone
dd = wait(i11, "DDEATH")
nb = wait(i11, "NBIRTH")
db = wait(i11, "DBIRTH", 1)
time.sleep(0.5)
check(len(dd) == 1 and dd[0][1] == f"{T}/DDEATH/{N}/modbus1" and "seq" in dd[0][2], "device removed: DDEATH modbus1 with seq",
      [x[1] for x in dd])
check(nb and dd and nb[0][0] >= dd[0][0] and [x[1] for x in since(i11, "DBIRTH")] == [f"{T}/DBIRTH/{N}/meter1"],
      "then NBIRTH and only DBIRTH meter1")
st = status()
check(st["devices"] == 1 and st["metrics"] == 8, "status: 1 device, 8 metrics", st)

print("== step 3: the will and bdSeq")
i12 = mark()
kids = subprocess.run(["pgrep", "-P", str(pub.pid)], capture_output=True, text=True).stdout.split()
if kids:
    os.kill(int(kids[0]), signal.SIGKILL)
dth = wait(i12, "NDEATH", timeout=12)
check(len(dth) == 1 and by_name(dth[0][2])["bdSeq"]["value"] == 0, "worker killed: the broker sends the will, NDEATH bdSeq 0",
      dth and dth[0][2])
nb = wait(i12, "NBIRTH", timeout=12)
check(nb and by_name(nb[0][2])["bdSeq"]["value"] == 1, "new worker: NBIRTH bdSeq 1 from the file", nb and by_name(nb[0][2])["bdSeq"])
i14 = mark()
stop()
dth = wait(i14, "NDEATH")
check(len(dth) == 1 and by_name(dth[0][2])["bdSeq"]["value"] == 1, "clean stop: NDEATH bdSeq 1", dth and dth[0][2])

print("== step 6: broker outage")
start(config())
wait(mark(), "NBIRTH")
time.sleep(1.0)
broker_stop()
t_down = time.time()
for k in range(5):
    pool("set io.di1 " + str(k % 2))
    pool("set plc.arr %d 2 3" % (10 + k))
    time.sleep(0.7)
time.sleep(0.5)
st = status()
check(st["state"] != "online" and st["buffered"] >= 5, f"down: {st['buffered']} DATA buffered", st)
backlog_ts_max = time.time()
i15 = mark()
broker_start()
nb = wait(i15, "NBIRTH", timeout=70)
time.sleep(2.0)
for z in since(i15, "NBIRTH")[:1] + since(i15, "DBIRTH"):
    for x in z[2]["metrics"]:
        if "alias" in x:
            ALIAS[x["alias"]] = ("", x["name"], x["datatype"])
got = [z for z in since(i15) if z[1].split("/")[2] in ("NBIRTH", "DBIRTH", "NDATA", "DDATA")]
kinds = [z[1].split("/")[2] for z in got]
check(kinds[:2] == ["NBIRTH", "DBIRTH"], "after the outage: births first", kinds[:4])
bd = by_name(nb[0][2])["bdSeq"]["value"] if nb else None
check(bd is not None and bd >= 3, f"bdSeq {bd}: one up per connect attempt (file says {open(BDSEQ).read().strip()})")
hist = [z for z in got if z[1].endswith("NDATA/" + N) and all(x.get("is_historical") for x in z[2]["metrics"])]
check(len(hist) >= 5, f"{len(hist)} NDATA marked historical")
check(hist and all(x["timestamp"] / 1000 < backlog_ts_max for z in hist for x in z[2]["metrics"]),
      "with the time they were read, before the reconnect")
vals = [x["value"] for z in hist for x in z[2]["metrics"] if ALIAS.get(x["alias"], ("", ""))[1] == "plc/arr/0"]
check(vals == sorted(vals) and 14 in vals, f"plc/arr/0 history in order: {vals}")
seqs = [z[2]["seq"] for z in got]
check(seqs == list(range(len(seqs))), "seq 0.. across births and backlog, given at send time", seqs)
i16 = mark()
pool("set io.di1 1" if by_name(nb[0][2])["io/di1"]["value"] is False else "set io.di1 0")
nd = wait(i16, "NDATA")
check(nd and not any(x.get("is_historical") for x in nd[0][2]["metrics"]), "live DATA after: not historical")
print("== step 6: tag change while buffered")
broker_stop()
time.sleep(1.5)
for k in range(3):
    pool("set plc.arr %d 2 3" % (20 + k))
    time.sleep(0.6)
b_before = status()["buffered"]
pool("unit meter1.voltage kV")
time.sleep(0.5)
st = status()
check(b_before >= 3 and st["buffered"] == 0 and st["dropped"] >= b_before, f"tag list changed: {b_before} dropped", st)
i17 = mark()
broker_start()
nb = wait(i17, "NBIRTH", timeout=70)
time.sleep(1.5)
check(nb and not [z for z in since(i17, "NDATA") if any(x.get("is_historical") for x in z[2]["metrics"])],
      "after: births, no old backlog")
stop()

print("== step 7: primary host")
STATE3 = "spBv1.0/STATE/scada1"
send(STATE3, b"", retain=True)
i18 = mark()
start(config(primaryHostId="scada1"))
time.sleep(3)
st = status()
check(not since(i18, "NBIRTH") and st["state"] == "waiting for host" and st["hostOnline"] is False,
      "no STATE: connected, no births, waiting for host", st)
send(STATE3, json.dumps({"online": True, "timestamp": int(time.time() * 1000)}).encode(), retain=True)
nb = wait(i18, "NBIRTH")
check(len(nb) == 1 and wait_state("online")["state"] == "online", "STATE online: NBIRTH, state online")
bd1 = by_name(nb[0][2])["bdSeq"]["value"] if nb else -1
i19 = mark()
send(STATE3, json.dumps({"online": False, "timestamp": int(time.time() * 1000)}).encode(), retain=True)
dth = wait(i19, "NDEATH")
time.sleep(3)
check(len(dth) == 1 and by_name(dth[0][2])["bdSeq"]["value"] == bd1 and not since(i19, "NBIRTH"),
      "STATE offline: NDEATH with that bdSeq, no births while offline", [x[1] for x in since(i19)])
send(STATE3, json.dumps({"online": True, "timestamp": int(time.time() * 1000)}).encode(), retain=True)
nb = wait(i19, "NBIRTH", timeout=10)
check(len(nb) == 1 and by_name(nb[0][2])["bdSeq"]["value"] > bd1, "online again: reconnect, NBIRTH with a new bdSeq",
      nb and by_name(nb[0][2])["bdSeq"])
stop()
send(STATE3, b"", retain=True)
i20 = mark()
start(config(primaryHostId="ign"))
time.sleep(2)
send("STATE/ign", b"ONLINE", retain=True)
nb = wait(i20, "NBIRTH")
check(len(nb) == 1, "Sparkplug 2.2 STATE/ign ONLINE also works")
stop()
send("STATE/ign", b"", retain=True)

print("== two services, two brokers")
PORT2 = free_port()
conf2 = os.path.join(WORK, "json-broker.conf")
with open(conf2, "w") as f:
    f.write(f"listener {PORT2} 127.0.0.1\nallow_anonymous true\npersistence false\n")
JCFG, JSTATUS = os.path.join(WORK, "two-mqtt.json"), os.path.join(WORK, "two-mqtt-status.json")
jmsgs = []


def broker2_start():
    p = subprocess.Popen([BROKER, "-c", conf2], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", PORT2), 0.2).close()
            break
        except OSError:
            time.sleep(0.05)
    q = subprocess.Popen([SUB, "-h", "127.0.0.1", "-p", str(PORT2), "-t", "#", "-v"], stdout=subprocess.PIPE, text=True)
    threading.Thread(target=lambda: [jmsgs.append(x.rstrip("\n")) for x in q.stdout], daemon=True).start()
    time.sleep(0.3)
    return p, q


def jstart():
    with open(JCFG, "w") as f:
        json.dump({"enabled": True, "host": "127.0.0.1", "port": PORT2, "clientId": "fxjson", "baseTopic": "fxjson", "keepAliveSec": 5,
                   "rules": [{"name": "p", "method": "periodic", "periodSec": 1, "data": {"tags": ["meter1.*"]}}]}, f)
    return subprocess.Popen([PUB, "--config", JCFG, "--status", JSTATUS], stderr=open(LOG, "a"), stdout=subprocess.DEVNULL, env=env)


def jstatus():
    for _ in range(20):
        try:
            with open(JSTATUS) as f:
                return json.load(f)
        except (OSError, ValueError):
            time.sleep(0.1)
    return {}


def jdata():
    return [json.loads(x.split(" ", 1)[1]) for x in jmsgs if x.startswith("fxjson/data/p ")]


b2, s2 = broker2_start()
i21 = mark()
jp = jstart()
start(config())
nb = wait(i21, "NBIRTH")
time.sleep(2.5)
js, st = jstatus(), status()
check(nb and len(jdata()) >= 2 and js["connected"] and st["connected"] and js["broker"].endswith(str(PORT2))
      and st["broker"].endswith(str(PORT)), "both connected, each to its own broker", (js.get("state"), st.get("state")))
check(not any(x.startswith("spBv1.0") for x in jmsgs) and not [m for m in msgs[i21:] if m[1].startswith("fxjson")],
      "no payload reaches the other's broker")

b2.terminate()
b2.wait(5)
s2.terminate()
time.sleep(3.5)
js = jstatus()
check(js["state"] == "error" and js["buffered"] >= 2 and status()["state"] == "online",
      f"JSON broker down: JSON buffers ({js['buffered']}), Sparkplug stays online")
check(js["pid"] and st["connects"] == status()["connects"], "and did not reconnect")

n0, jpid = js["buffered"], js["pid"]
i23 = mark()
stop()
start(config(minIntervalMs=600))            # what a save on the Sparkplug page does
nb = wait(i23, "NBIRTH")
wait_state("online")
js = jstatus()
check(nb and js["pid"] == jpid and js["buffered"] >= n0 and js["dropped"] == 0,
      f"Sparkplug saved and restarted: the JSON buffer is kept ({n0} -> {js['buffered']})")
jmsgs.clear()
b2, s2 = broker2_start()
end = time.time() + 40
while time.time() < end and not (jstatus().get("connected") and jstatus().get("buffered") == 0):
    time.sleep(0.2)
time.sleep(1.2)
ts = [x["ts"] for x in jdata()]
check(len(ts) >= n0 and all(900 <= b - a <= 1100 for a, b in zip(ts, ts[1:])), f"JSON broker back: {len(ts)} messages, no gap", ts)

i24 = mark()
st = status()
jp.terminate()
jp.wait(15)
jp = jstart()                               # what a save on the JSON page does
time.sleep(2)
s3 = status()
check(jstatus().get("connected") and s3["pid"] == st["pid"] and s3["connects"] == st["connects"] and s3["state"] == "online"
      and not since(i24, "NDEATH") and not since(i24, "NBIRTH"), "JSON saved and restarted: Sparkplug not touched", s3)

jmsgs.clear()
i22 = mark()
jp.terminate()
jp.wait(15)
stop()
check(wait(i22, "NDEATH") and any(x.startswith("fxjson/status ") and '"online":false' in x for x in jmsgs),
      "clean stop: NDEATH and JSON offline, each at its broker")
s2.terminate()
b2.terminate()

sub.terminate()
broker_stop()
tool.stdin.write("quit\n")
tool.stdin.flush()
log = open(LOG).read()
check("Sanitizer" not in log and "runtime error" not in log, "no sanitizer reports", log[-600:])
print(f"spb: {passed} passed, {failed} failed")
sys.exit(1 if failed else 0)
