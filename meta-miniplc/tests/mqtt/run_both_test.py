#!/usr/bin/env python3
"""JSON and Sparkplug B at the same time on the Pi, each to its own broker (design 04 step 9).

  run_both_test.py             end to end with faults
  run_both_test.py --timing    and then run_jitter_test.py (every load, then the real
                               plc-runtime for 2 minutes) while both send as much as they can
  run_both_test.py --gate      the same under the conditions of design 04 §8: TLS on both,
                               a rebirth command every 5 s, both brokers dropped every 10 s

The Modbus simulator on this PC feeds modbus1.a/b/c; two test brokers on this PC
take the JSON messages and the Sparkplug ones, which are read with spb_decode.py.

  - births with the device's values, then a change arrives on both sides
  - JSON broker stopped: Sparkplug goes on, JSON buffers and loses nothing; and the
    other way round (births first, then the backlog marked historical)
  - Sparkplug worker killed: NDEATH, restarted, new births, JSON untouched
  - rebirth command; Modbus device gone: quality 0, and back
  - the PLC program that is on the device keeps running: no missed cycle

The PLC project is left alone (--timing: run_jitter_test.py swaps and restores it).
The Modbus, MQTT and Sparkplug settings are saved first and put back afterwards.
Env: PI_IP (default 10.42.0.252), HOST_IP (this PC as the Pi sees it), SIM_PORT
(5021), JSON_PORT (1885), SPB_PORT (1886); --gate also 8885 and 8886 for TLS. Needs `bitbake mosquitto-native` once.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
import socket

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "modbus"))
sys.path.insert(0, HERE)
import modbus_sim as ms  # noqa: E402
import spb_decode as d  # noqa: E402

PI = os.environ.get("PI_IP", "10.42.0.252")
API = f"http://{PI}/api"
SIM_PORT = int(os.environ.get("SIM_PORT", "5021"))
MQ = os.path.abspath(os.path.join(HERE, "..", "..", "..", "build", "tmp", "sysroots-components", "x86_64",
                                  "mosquitto-native", "usr"))
SSH = ["ssh", "-o", "UserKnownHostsFile=/tmp/known_hosts_pi", "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes",
       f"root@{PI}"]
BASE, G, N = "fxboth", "fxg", "pi"
FILES = "modbus_master.json mqtt.json mqtt sparkplug.json sparkplug sparkplug_bdseq"
passed = failed = 0


def check(cond, what, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"  ok   {what}", flush=True)
    else:
        failed += 1
        print(f"  FAIL {what} {str(detail)[:600]}", flush=True)
    return bool(cond)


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
        return e.code, e.read().decode(errors="replace")


def wait(fn, sec):
    end = time.time() + sec
    while time.time() < end:
        try:
            v = fn()
            if v:
                return v
        except (OSError, KeyError, ValueError, TypeError, IndexError):
            pass
        time.sleep(0.2)
    return None


class Broker:
    """A broker that keeps the subscriber's session over a restart, and its subscriber."""

    def __init__(self, port, topic, work, tls=None):
        self.port, self.msgs, self.lock = port, [], threading.Lock()
        db = os.path.join(work, f"db{port}")
        os.mkdir(db)
        self.conf = os.path.join(work, f"b{port}.conf")
        with open(self.conf, "w") as f:
            f.write(f"listener {port} 0.0.0.0\nallow_anonymous true\npersistence true\npersistence_location {db}/\n"
                    "queue_qos0_messages true\nmax_queued_messages 20000\n")
            if tls:
                f.write(f"listener {tls} 0.0.0.0\ncafile {work}/ca.pem\ncertfile {work}/srv.pem\nkeyfile {work}/srv.key\n")
        self.tls = tls
        self.start()
        self.sub = subprocess.Popen([MQ + "/bin/mosquitto_sub", "-h", "127.0.0.1", "-p", str(port), "-c", "-i", "fxbothsub",
                                     "-q", "1", "-t", topic, "-F", "%t\t%x"], stdout=subprocess.PIPE, text=True)
        threading.Thread(target=self.read, daemon=True).start()
        time.sleep(0.5)

    def start(self):
        self.p = subprocess.Popen([MQ + "/sbin/mosquitto", "-c", self.conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if not wait(lambda: socket.create_connection(("127.0.0.1", self.port), 0.3).close() or True, 5):
            raise SystemExit(f"the test broker on port {self.port} did not start")

    def stop(self):
        self.p.terminate()
        self.p.wait(10)

    def read(self):
        for line in self.sub.stdout:
            t, _, x = line.rstrip("\n").partition("\t")
            with self.lock:
                self.msgs.append((time.time(), t, bytes.fromhex(x)))

    def mark(self):
        with self.lock:
            return len(self.msgs)

    def since(self, i=0):
        with self.lock:
            return self.msgs[i:]

    def close(self):
        self.sub.terminate()
        if self.p.poll() is None:
            self.stop()


def jdata(i=0, rule=None):
    return [json.loads(b) for _, t, b in J.since(i) if t.startswith(f"{BASE}/data/{rule or ''}")]


def sdata(i=0, kind=None):
    return [(t, d.decode(b)) for _, t, b in S.since(i) if t.startswith("spBv1.0/") and (not kind or t.split("/")[2] == kind)]


def st(which):
    return call("GET", f"/config/{which}/status")[1]


def births(i, dev="modbus1"):
    """Newest NBIRTH and DBIRTH of one device since i, when both are there."""
    nb = sdata(i, "NBIRTH")
    db = [m for t, m in sdata(i, "DBIRTH") if t.endswith("/" + dev)]
    return (nb[-1][1], db[-1]) if nb and db else None


def metric(msg, name):
    return next((m for m in msg["metrics"] if m.get("name") == name), {})


def quality(m):
    return m.get("properties", {}).get("Quality", {}).get("value")


def seq_gaps(i=0):
    """Sparkplug: every NBIRTH has seq 0, every message after it the next one (mod 256)."""
    bad, last, n = [], None, 0
    for t, m in sdata(i):
        kind = t.split("/")[2]
        if kind in ("NDEATH", "NCMD", "DCMD", "STATE"):
            continue
        n += 1
        if kind == "NBIRTH":
            if m["seq"] != 0:
                bad.append((t, m["seq"]))
        elif last is not None and m["seq"] != (last + 1) % 256:
            bad.append((t, last, m["seq"]))
        last = m["seq"]
    return bad, n


def json_gaps(i=0):
    """Per start of the publisher (seq starts again): missing numbers and doubles."""
    seqs = [m["seq"] for m in jdata(i)]
    return [(a, b) for a, b in zip(seqs, seqs[1:]) if b != a + 1 and b > 3], len(seqs)


def rd(name, addr, pool):
    return {"name": name, "enabled": True, "unitId": 1, "fn": "holding", "address": addr, "dataType": "uint16", "quantity": 1,
            "wordOrder": "ABCD", "multiplier": 1, "poolAddress": pool}


def worker(which):
    sup = ssh(f"cat /run/{which}.pid").strip()
    return sup, ssh(f"for p in $(pidof mqtt-publisher); do [ \"$(awk '/^PPid/{{print $2}}' /proc/$p/status)\" = {sup} ] && echo $p; done").strip()


def end_to_end(u, sim, host):
    print("== both on, each to its own broker")
    i, j = S.mark(), J.mark()
    code, r = call("POST", "/config/mqtt", {
        "enabled": True, "host": host, "port": J.port, "clientId": "fxboth-json", "baseTopic": BASE, "keepAliveSec": 5, "qos": 1,
        # six messages a second, each with every tag and 256 registers: far more than a plant would set up
        "rules": [{"name": f"all{k}", "method": "periodic", "periodSec": 1,
                   "data": {"tags": ["sys.*", "io.*", "plc.*", "modbus1.*"], "registers": [{"start": 0, "count": 256}]}} for k in range(6)]})
    check(code == 200, "JSON settings saved", (code, r))
    code, r = call("POST", "/config/sparkplug", {
        "enabled": True, "host": host, "port": S.port, "keepAliveSec": 5, "groupId": G, "edgeNodeId": N, "minIntervalMs": 100})
    check(code == 200, "Sparkplug settings saved", (code, r))
    ok = wait(lambda: st("mqtt")["state"] == "connected" and st("sparkplug")["state"] == "online", 30)
    if not check(ok, "JSON connected, Sparkplug online", (st("mqtt"), st("sparkplug"))):
        raise SystemExit("set up failed, not going on")
    s = st("sparkplug")
    check(st("mqtt")["broker"] == f"{host}:{J.port}" and s["broker"] == f"{host}:{S.port}", "two brokers")
    check(not [t for _, t, _ in J.since() if t.startswith("spBv1.0")] and not [t for _, t, _ in S.since() if t.startswith(BASE)],
          "nothing of one on the other's broker")

    nb, db = wait(lambda: births(i), 10) or ({"metrics": []}, {"metrics": []})
    names = [m.get("name") for m in nb["metrics"]]
    check(nb.get("seq") == 0 and "bdSeq" in names and "Node Control/Rebirth" in names and "sys/cpu_temp" in names
          and "plc/state" in names, f"NBIRTH with {len(names)} metrics", names)
    check(not [x for x in names if x and x.startswith("mqtt/")], "no mqtt.* metrics")
    a = metric(db, "a")
    check(a.get("value") == 10 and quality(a) == 192 and metric(db, "b").get("value") == 30, "DBIRTH modbus1: a = 10 good, b = 30", db)
    cpu = metric(nb, "sys/cpu_temp")
    check(20 < cpu.get("value", 0) < 90, f"cpu_temp {cpu.get('value')}", cpu)

    print("== a change arrives on both")
    alias = a.get("alias")

    def dd(i0, val):
        return [m for t, msg in sdata(i0, "DDATA") for m in msg["metrics"] if m.get("alias") == alias and m.get("value") == val]
    i, j, t0 = S.mark(), J.mark(), time.time()
    u.put(0, [150])
    check(wait(lambda: dd(i, 150), 5), f"DDATA a = 150 ({(time.time() - t0) * 1000:.0f} ms)", sdata(i, "DDATA")[:2])
    check(wait(lambda: [m for m in jdata(j) if m["values"]["modbus1.a"]["v"] == 150], 5), "JSON a = 150", jdata(j)[-1:])

    print("== JSON broker stopped: Sparkplug goes on")
    j0 = J.mark()
    J.stop()
    check(wait(lambda: st("mqtt")["state"] == "error", 20), "JSON state error", st("mqtt"))
    i, c0 = S.mark(), st("sparkplug")["connects"]
    u.put(0, [151])
    check(wait(lambda: dd(i, 151), 5), "Sparkplug still sends changes")
    time.sleep(4)
    s = st("mqtt")
    check(s["buffered"] >= 20 and s["dropped"] == 0, f"JSON buffers ({s['buffered']})", s)
    J.start()
    check(wait(lambda: st("mqtt")["state"] == "connected" and st("mqtt")["buffered"] <= 6, 80), "JSON back, backlog sent", st("mqtt"))
    time.sleep(2)
    gaps, n = json_gaps(j0)
    check(n > 20 and not gaps, f"no JSON message lost or doubled ({n})", gaps[:5])
    check(st("sparkplug")["connects"] == c0 and not sdata(i, "NBIRTH"), "Sparkplug never reconnected", st("sparkplug"))

    print("== Sparkplug broker stopped: JSON goes on")
    i, j, c0 = S.mark(), J.mark(), st("mqtt")["connects"]
    S.stop()
    check(wait(lambda: st("sparkplug")["state"] != "online", 20), "Sparkplug state not online", st("sparkplug"))
    for v in (160, 161, 162):
        u.put(0, [v])
        time.sleep(1)
    check(st("sparkplug")["buffered"] >= 3, f"Sparkplug buffers ({st('sparkplug')['buffered']})", st("sparkplug"))
    check(len(jdata(j)) >= 12 and st("mqtt")["connects"] == c0, f"JSON kept sending ({len(jdata(j))})", st("mqtt"))
    i = S.mark()
    S.start()
    check(wait(lambda: st("sparkplug")["state"] == "online" and st("sparkplug")["buffered"] <= 5, 80), "Sparkplug back, backlog sent",
          st("sparkplug"))
    nb, db = wait(lambda: births(i), 10) or ({}, {"metrics": []})
    check(metric(db, "a").get("value") == 162, "births first, with the value now", metric(db, "a"))
    alias = metric(db, "a").get("alias")
    old = wait(lambda: {m["value"] for v in (160, 161, 162) for m in dd(i, v) if m.get("is_historical")} >= {160, 161}, 10)
    check(old, "then 160 and 161, marked historical", sdata(i, "DDATA")[:3])

    print("== Sparkplug worker killed: JSON untouched")
    time.sleep(1)
    sup, w = worker("sparkplug-publisher")
    jw = worker("mqtt-publisher")
    bd = metric(births(0)[0], "bdSeq").get("value")
    check(w and jw[1], "own worker process each", (w, jw))
    i = S.mark()
    ssh(f"kill -9 {w}")
    nb, db = wait(lambda: births(i), 30) or ({"metrics": []}, {"metrics": []})
    death = sdata(i, "NDEATH")
    check(death and metric(death[0][1], "bdSeq").get("value") == bd, f"NDEATH with bdSeq {bd}", death[:1])
    check(metric(nb, "bdSeq").get("value") == (bd + 1) % 256, "new births with the next bdSeq", metric(nb, "bdSeq"))
    check(worker("sparkplug-publisher")[0] == sup and worker("mqtt-publisher") == jw and st("mqtt")["connects"] == c0,
          "JSON: same process, same connection")

    print("== rebirth command")
    time.sleep(5.5)
    i = S.mark()
    path = os.path.join(WORK, "cmd")
    with open(path, "wb") as f:
        f.write(d.ncmd_rebirth())
    subprocess.run([MQ + "/bin/mosquitto_pub", "-h", "127.0.0.1", "-p", str(S.port), "-t", f"spBv1.0/{G}/NCMD/{N}", "-f", path], check=True)
    r = wait(lambda: births(i), 10)
    check(r and metric(r[0], "bdSeq").get("value") == (bd + 1) % 256, "births again, same bdSeq", r and metric(r[0], "bdSeq"))

    print("== Modbus device gone")
    alias = metric(r[1], "a").get("alias") if r else alias
    i = S.mark()

    def qual(i0, good):
        return [m for t, msg in sdata(i0) if t.split("/")[2] in ("DDATA", "DBIRTH") and t.endswith("/modbus1") for m in msg["metrics"]
                if (m.get("alias") == alias or m.get("name") == "a") and quality(m) == good]
    sim.stop()
    check(wait(lambda: qual(i, 0), 30), "a turns quality 0")
    i = S.mark()
    sim.start()
    check(wait(lambda: qual(i, 192), 30), "and 192 again")

    print("== order")
    time.sleep(1)
    bad, n = seq_gaps()
    check(n > 50 and not bad, f"Sparkplug seq without a gap ({n} messages)", bad[:5])


def certs(host):
    """A CA and a server certificate for this PC's address, in WORK."""
    def ssl(*a):
        subprocess.run(["openssl", *a], check=True, capture_output=True, cwd=WORK)
    ssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "ca.key", "-out", "ca.pem", "-days", "2", "-subj", "/CN=fxboth CA")
    ssl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", "srv.key", "-out", "srv.csr", "-subj", "/CN=fxboth")
    with open(os.path.join(WORK, "san"), "w") as f:
        f.write(f"subjectAltName=IP:{host}\n")
    ssl("x509", "-req", "-in", "srv.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial", "-days", "2", "-extfile", "san", "-out", "srv.pem")


def jitter():
    env = dict(os.environ, PI_IP=PI)
    script = os.path.join(HERE, "..", "plc", "run_jitter_test.py")
    for args in ([], ["--runtime", "--minutes", "2"]):
        r = subprocess.run([sys.executable, script, *args], env=env, text=True, capture_output=True, timeout=900)
        print("    " + (r.stdout + r.stderr).strip().replace("\n", "\n    "), flush=True)
        check(r.returncode == 0, f"run_jitter_test.py {' '.join(args)}".strip())


def gate(host):
    print("== timing gate: TLS, rebirth every 5 s, both brokers dropped every 10 s", flush=True)
    with open(os.path.join(WORK, "ca.pem")) as f:
        ca = f.read()
    for which, b in (("mqtt", J), ("sparkplug", S)):
        cfg = call("GET", f"/config/{which}")[1]
        keep = {k: cfg[k] for k in ("enabled", "host", "clientId", "username", "keepAliveSec", "qos", "baseTopic", "rules", "groupId",
                                    "edgeNodeId", "primaryHostId", "minIntervalMs", "deadbands") if k in cfg}
        code, r = call("POST", f"/config/{which}", dict(keep, port=b.tls, tls={"enabled": True, "verifyServer": True}, tlsFiles={"ca": ca}))
        check(code == 200, f"{which}: TLS settings saved", (code, r))
    both = lambda: st("mqtt")["state"] == "connected" and st("sparkplug")["state"] == "online"  # noqa: E731
    if not check(wait(both, 40), "both connected with TLS", (st("mqtt"), st("sparkplug"))):
        return
    i, j, j0, s0 = S.mark(), J.mark(), st("mqtt"), st("sparkplug")
    cmd = os.path.join(WORK, "cmd")
    with open(cmd, "wb") as f:
        f.write(d.ncmd_rebirth())
    stop, drops = threading.Event(), [0]

    def rebirths():
        while not stop.wait(5):
            subprocess.run([MQ + "/bin/mosquitto_pub", "-h", "127.0.0.1", "-p", str(S.port), "-t", f"spBv1.0/{G}/NCMD/{N}", "-f", cmd],
                           stderr=subprocess.DEVNULL)

    def dropping():
        while not stop.wait(10):
            for b in (J, S):
                b.stop()
            time.sleep(0.5)
            for b in (J, S):
                b.start()
            drops[0] += 1
    th = [threading.Thread(target=f) for f in (rebirths, dropping)]
    for t in th:
        t.start()
    try:
        jitter()
    finally:
        stop.set()
        for t in th:
            t.join(30)
    check(wait(both, 70), "both connected again at the end", (st("mqtt"), st("sparkplug")))
    check(wait(lambda: st("mqtt")["buffered"] <= 6, 30), "JSON backlog sent", st("mqtt"))
    time.sleep(2)
    j1, s1 = st("mqtt"), st("sparkplug")
    print(f"    {drops[0]} drops; JSON {len(jdata(j))} messages, {j1['connects'] - j0['connects']} reconnects; Sparkplug {len(sdata(i))} messages, "
          f"{s1['connects'] - s0['connects']} reconnects, {s1['rebirths'] - s0['rebirths']} rebirths", flush=True)
    check(drops[0] >= 10 and j1["connects"] - j0["connects"] >= 10 and s1["connects"] - s0["connects"] >= 10
          and s1["rebirths"] - s0["rebirths"] >= 10, "dropped, reconnected and reborn again and again")
    seqs = {m["seq"] for m in jdata(j)}
    lost = [x for x in range(min(seqs), max(seqs) + 1) if x not in seqs]
    check(not lost and j1["dropped"] == j0["dropped"], f"no JSON message lost ({len(seqs)})", lost[:10])
    check(j1["pid"] == j0["pid"] and s1["pid"] == s0["pid"], "neither publisher restarted")


def timing():
    print("== timing, both sending", flush=True)
    i, j, s0, j0 = S.mark(), J.mark(), st("sparkplug"), st("mqtt")
    t0 = time.time()
    jitter()
    sec = time.time() - t0
    wait(lambda: st("mqtt")["state"] == "connected" and st("sparkplug")["state"] == "online", 30)
    nj, ns = len(jdata(j)), len(sdata(i))
    check(nj / sec > 4 and ns / sec > 1, f"both sent the whole time: {nj / sec:.1f} JSON and {ns / sec:.1f} Sparkplug messages a second")
    gaps, _ = json_gaps(j)
    bad, _ = seq_gaps(i)
    check(not gaps and not bad, "nothing lost", (gaps[:5], bad[:5]))
    s1, j1 = st("sparkplug"), st("mqtt")
    check(s1["dropped"] == s0["dropped"] and j1["dropped"] == j0["dropped"], "nothing dropped", (s1, j1["dropped"]))
    check(s1["pid"] == s0["pid"] and j1["pid"] == j0["pid"], "neither publisher restarted", (s0["pid"], s1["pid"], j0["pid"], j1["pid"]))


def main():
    global J, S, WORK
    host = os.environ.get("HOST_IP") or ssh("echo $SSH_CLIENT").split()[0]
    print(f"== JSON + Sparkplug B, Pi {PI}, this PC {host}")
    WORK = tempfile.mkdtemp(prefix="fxboth")
    J = S = None
    with_tls = "--gate" in sys.argv
    if with_tls:
        certs(host)
    if "ready" not in ssh(f"cd /etc/plc && rm -rf /tmp/fxboth && mkdir /tmp/fxboth && for f in {FILES}; do [ ! -e $f ] || cp -a $f /tmp/fxboth/ || exit 1; done; echo ready"):
        raise SystemExit("could not save the device's settings, nothing changed")
    sim = ms.Sim(SIM_PORT)
    u = sim.units[1]
    u.put(0, [10, 30, 7])
    try:
        sim.start()
        J = Broker(int(os.environ.get("JSON_PORT", "1885")), BASE + "/#", WORK, 8885 if with_tls else None)
        S = Broker(int(os.environ.get("SPB_PORT", "1886")), "spBv1.0/#", WORK, 8886 if with_tls else None)
        code, r = call("POST", "/config/modbus/master", {
            "connection": {"enabled": True, "transport": "tcp", "ip": host, "port": SIM_PORT, "pollMs": 200},
            "reads": [rd("a", 0, 7000), rd("b", 1, 7001), rd("c", 2, 7002)]})
        check(code == 204, "Modbus settings saved", (code, r))
        check(wait(lambda: [t for t in call("GET", "/tags/values?prefix=modbus1.a")[1]["tags"] if t["value"] == 10 and t["quality"] == "good"], 15),
              "modbus1.a = 10")
        p0 = call("GET", "/plc/status")[1]
        end_to_end(u, sim, host)
        p1 = call("GET", "/plc/status")[1]
        check(p1["state"] == p0["state"] and p1["missed"] == p0["missed"] and p1["lateMaxUs"] <= 1000 and p1["crashes"] == p0["crashes"],
              f"PLC program went on ({p1['state']}): no missed cycle, start at most {p1['lateMaxUs']} us late", p1)
        if "--timing" in sys.argv:
            timing()
        if with_tls:
            gate(host)
    finally:
        ssh(f"/etc/init.d/mqtt-publisher stop; /etc/init.d/sparkplug-publisher stop; cd /etc/plc && rm -rf {FILES} && cp -a /tmp/fxboth/. /etc/plc/ && "
            "rm -rf /tmp/fxboth; /etc/init.d/plc-firmware restart; sleep 2; /etc/init.d/modbus-poller restart; "
            "/etc/init.d/mqtt-publisher start; /etc/init.d/sparkplug-publisher start", timeout=90)
        print("(put the Modbus, MQTT and Sparkplug settings back)")
        sim.stop()
        for b in (J, S):
            if b:
                b.close()
        shutil.rmtree(WORK, ignore_errors=True)
    print(f"mqtt both: {passed} passed, {failed} failed")
    print("ALL PASS" if not failed else "FAILED")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
