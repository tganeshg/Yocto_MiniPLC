#!/usr/bin/env python3
"""JSON and Sparkplug B as two services, each with its own broker, over REST on this
PC (design 04): the real plc-firmware, init scripts and mqtt-publisher in a sandbox
(host/stack.sh). JSON goes to a plain broker, Sparkplug B to a TLS broker with login.

  stack_test.py WORKDIR

Checked: separate settings, files and certificates; a save restarts only its own
service, and the other keeps its connection, process and buffered messages; two
clients with one id on one broker are refused; settings from before the split load.
"""
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

import spb_decode as d

WORK = os.path.abspath(sys.argv[1])
HERE = os.path.dirname(os.path.abspath(__file__))
MQ = os.path.abspath(os.path.join(HERE, "../../../build/tmp/sysroots-components/x86_64/mosquitto-native/usr"))
ST = os.path.join(WORK, "stack")
ETC = os.path.join(ST, "etc-plc")
API = "http://127.0.0.1:5080/api"
passed = failed = 0


def check(cond, what, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"  ok   {what}")
    else:
        failed += 1
        print(f"  FAIL {what} {detail}")


def call(path, body=None):
    req = urllib.request.Request(API + path, data=None if body is None else json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, json.loads(r.read().decode() or "null")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode() or "null")


def status(svc):
    return call(f"/config/{svc}/status")[1]


def wait_state(svc, want, timeout=20):
    end, st = time.time() + timeout, {}
    while time.time() < end:
        st = status(svc)
        if st.get("state") == want and st.get("running"):
            return st
        time.sleep(0.3)
    return st


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def port_open(p):
    try:
        socket.create_connection(("127.0.0.1", p), 0.2).close()
        return True
    except OSError:
        return False


def ossl(*a):
    subprocess.run(["openssl", *a], check=True, capture_output=True, cwd=WORK)


if port_open(5080):
    sys.exit("port 5080 is in use on this PC")
os.makedirs(WORK, exist_ok=True)
shutil.rmtree(ETC, ignore_errors=True)

# ---- two brokers -----------------------------------------------------------------------
PJ, PS, PLAIN = free_port(), free_port(), free_port()     # JSON, Sparkplug TLS, its plain side for the subscriber
ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=stack CA", "-keyout", "st-ca.key", "-out", "st-ca.pem")
with open(f"{WORK}/st.ext", "w") as f:
    f.write("subjectAltName=IP:127.0.0.1\n")
ossl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=srv", "-keyout", "st-srv.key", "-out", "st-srv.csr")
ossl("x509", "-req", "-in", "st-srv.csr", "-CA", "st-ca.pem", "-CAkey", "st-ca.key", "-CAcreateserial", "-days", "2", "-extfile", "st.ext",
     "-out", "st-srv.pem")
CA = open(f"{WORK}/st-ca.pem").read()
subprocess.run([f"{MQ}/bin/mosquitto_passwd", "-b", "-c", f"{WORK}/st-pw", "scada", "spb-test-pw"], check=True, capture_output=True)
with open(f"{WORK}/st-json.conf", "w") as f:
    f.write(f"listener {PJ} 127.0.0.1\nallow_anonymous true\npersistence false\n")
with open(f"{WORK}/st-spb.conf", "w") as f:
    f.write(f"per_listener_settings true\npersistence false\nlistener {PLAIN} 127.0.0.1\nallow_anonymous true\n"
            f"listener {PS} 127.0.0.1\nallow_anonymous false\npassword_file {WORK}/st-pw\n"
            f"cafile {WORK}/st-ca.pem\ncertfile {WORK}/st-srv.pem\nkeyfile {WORK}/st-srv.key\n")
procs = []


def run(cmd, **kw):
    p = subprocess.Popen(cmd, stderr=subprocess.DEVNULL, **kw)
    procs.append(p)
    return p


def broker(conf, port):
    p = run([f"{MQ}/sbin/mosquitto", "-c", f"{WORK}/{conf}"], stdout=subprocess.DEVNULL)
    for _ in range(50):
        if port_open(port):
            return p
        time.sleep(0.1)
    sys.exit("a test broker did not start")


def subscriber(port, into):
    p = run([f"{MQ}/bin/mosquitto_sub", "-h", "127.0.0.1", "-p", str(port), "-t", "#", "-F", "%t\t%x"], stdout=subprocess.PIPE, text=True)

    def rd():
        for line in p.stdout:
            t, _, x = line.rstrip("\n").partition("\t")
            into.append((t, bytes.fromhex(x)))
    threading.Thread(target=rd, daemon=True).start()
    time.sleep(0.3)
    return p


jm, sm = [], []
try:
    bj, bs = broker("st-json.conf", PJ), broker("st-spb.conf", PLAIN)
    subj = subscriber(PJ, jm)
    subscriber(PLAIN, sm)
    log = open(f"{WORK}/stack.log", "w")
    stack = subprocess.Popen([f"{HERE}/host/stack.sh", ST], stdout=log, stderr=log)
    end = time.time() + 180
    while time.time() < end and stack.poll() is None and not port_open(5080):
        time.sleep(0.3)
    if not port_open(5080):
        sys.exit("the stack did not start:\n" + open(f"{WORK}/stack.log").read()[-2000:])

    print("== never set up")
    j, s = call("/config/mqtt")[1], call("/config/sparkplug")[1]
    check(j["saved"] is False and s["saved"] is False and not j["enabled"] and not s["enabled"] and s["host"] == "", "both off, no broker")
    check("sparkplug" not in j and "json" not in j and "qos" not in s and "baseTopic" not in s, "each has only its own settings")
    check([(r["name"], r["method"], r.get("periodSec"), r["data"]["tags"]) for r in s.get("rules", [])] == [("changes", "periodic", 1, ["*"])],
          "Sparkplug never set up: one rule, periodic 1 s, every tag", s.get("rules"))
    check(s["defaults"]["clientId"] == j["defaults"]["clientId"] + "-spb" and s["defaults"]["groupId"] == "flexidon"
          and s["defaults"]["edgeNodeId"] == j["defaults"]["clientId"], "Sparkplug defaults", s["defaults"])
    a, b = wait_state("mqtt", "off", 6), wait_state("sparkplug", "off", 6)
    check(a["state"] == b["state"] == "off" and a["pid"] != b["pid"], "two processes, both off", (a, b))

    JSON = {"enabled": True, "host": "127.0.0.1", "port": PJ, "clientId": "stj", "baseTopic": "stj", "keepAliveSec": 5,
            "rules": [{"name": "p", "method": "periodic", "periodSec": 1, "data": {"tags": ["sys.*", "mqtt.*"]}}]}
    SPB = {"enabled": True, "host": "127.0.0.1", "port": PS, "clientId": "sts", "username": "scada", "password": "spb-test-pw",
           "keepAliveSec": 5, "tls": {"enabled": True, "verifyServer": True}, "groupId": "plant", "edgeNodeId": "n1",
           "rules": [{"name": "p", "method": "periodic", "periodSec": 1, "data": {"tags": ["*"]}}]}

    print("== Sparkplug settings refused")
    for change, want in (({"host": ""}, "host: is required"), ({"port": 0}, "port"), ({"groupId": "a/b"}, "groupId"),
                         ({"edgeNodeId": "a b"}, "edgeNodeId"),
                         ({"rules": []}, "rules: at least one rule when Sparkplug B is on"),
                         ({"rules": [{"name": "d", "method": "deadband", "data": {"tags": ["*"]}}]}, "rules[0].method"),
                         ({"tlsFiles": {"ca": "hello"}}, "tlsFiles.ca: not a PEM"),
                         ({"tlsFiles": {"cert": CA}}, "tlsFiles: the client certificate and its key")):
        code, r = call("/config/sparkplug", dict(SPB, **change))
        check(code == 400 and (r or {}).get("error", "").startswith(want), f"{list(change)[0]} -> {(r or {}).get('error')}")
    check(not os.path.exists(f"{ETC}/sparkplug.json") and not os.path.exists(f"{ETC}/sparkplug"), "nothing written")

    print("== both on, each to its own broker")
    code, r = call("/config/mqtt", JSON)
    check(code == 200, "JSON saved", r)
    js = wait_state("mqtt", "connected")
    code, r = call("/config/sparkplug", dict(SPB, tlsFiles={"ca": CA}))
    check(code == 200 and r["passwordSet"] is True and "password" not in r and r["tlsFiles"]["ca"], "Sparkplug saved with its CA and login", r)
    sp = wait_state("sparkplug", "online")
    check(js["state"] == "connected" and js["broker"].endswith(str(PJ)), "JSON connected to its broker", js)
    check(sp["state"] == "online" and sp["broker"].endswith(str(PS)) and sp["groupId"] == "plant", "Sparkplug online at its TLS broker", sp)
    js2 = status("mqtt")
    check(js2["pid"] == js["pid"] and js2["connects"] == 1, "JSON not restarted by the Sparkplug save")
    check(sorted(os.listdir(f"{ETC}/sparkplug")) == ["ca.pem"] and not (os.path.isdir(f"{ETC}/mqtt") and os.listdir(f"{ETC}/mqtt")),
          "the CA is in the Sparkplug folder only")
    check(os.stat(f"{ETC}/sparkplug.json").st_mode & 0o777 == 0o600 and "spb-test-pw" not in open(f"{ETC}/mqtt.json").read(),
          "settings 0600, the login only in sparkplug.json")
    check("spb-test-pw" not in json.dumps(call("/config/sparkplug")[1]), "GET never returns the password")
    time.sleep(2.5)
    check(len([m for m in jm if m[0] == "stj/data/p"]) >= 2 and not any(m[0].startswith("spBv") for m in jm), "JSON data at the JSON broker only")
    nb = [m for m in sm if m[0] == "spBv1.0/plant/NBIRTH/n1"]
    check(len(nb) == 1 and any(x.get("name") == "sys/cpu_temp" for x in d.decode(nb[0][1])["metrics"]) and not any(m[0].startswith("stj") for m in sm),
          "the birth at the Sparkplug broker only")
    tv = {t["id"]: t["value"] for t in call("/tags/values")[1]["tags"]}
    check(tv.get("mqtt.connected") is True and tv.get("mqtt.spb_connected") is True, "tags mqtt.connected and mqtt.spb_connected")

    print("== same client id on the same broker")
    code, r = call("/config/sparkplug", dict(SPB, port=PJ, tls={"enabled": False}, clientId="stj"))
    check(code == 400 and "clientId: JSON uses the same one" in r["error"], "refused on the Sparkplug side", r)
    check(status("sparkplug")["pid"] == sp["pid"], "and nothing restarted")

    print("== a save leaves the other's buffer alone")
    bj.terminate()
    bj.wait(5)
    subj.terminate()
    wait_state("mqtt", "error", 10)
    time.sleep(3.2)
    js = status("mqtt")
    check(js["buffered"] >= 3 and status("sparkplug")["state"] == "online", f"JSON broker down: {js['buffered']} buffered, Sparkplug online")
    body = dict(SPB, keepAliveSec=6)
    del body["password"]
    call("/config/sparkplug", body)
    sp2 = wait_state("sparkplug", "online")
    js2 = status("mqtt")
    check(sp2["state"] == "online" and sp2["pid"] != sp["pid"], "Sparkplug restarted, online again with the kept password", sp2)
    check(js2["pid"] == js["pid"] and js2["buffered"] >= js["buffered"] and js2["dropped"] == 0,
          f"the JSON buffer is kept ({js['buffered']} -> {js2['buffered']})", js2)
    jm.clear()
    bj = broker("st-json.conf", PJ)
    subscriber(PJ, jm)
    end = time.time() + 40
    while time.time() < end and not (status("mqtt").get("connected") and status("mqtt")["buffered"] == 0):
        time.sleep(0.3)
    ts = [json.loads(m[1])["ts"] for m in jm if m[0] == "stj/data/p"]
    check(len(ts) >= js2["buffered"] and all(800 <= y - x <= 1300 for x, y in zip(ts, ts[1:])), f"broker back: {len(ts)} messages, none missing", ts)

    n = len(sm)
    call("/config/mqtt", dict(JSON, qos=0))
    check(wait_state("mqtt", "connected")["state"] == "connected", "JSON saved and connected again")
    sp3 = status("sparkplug")
    check(sp3["pid"] == sp2["pid"] and sp3["connects"] == sp2["connects"] and not [m for m in sm[n:] if "DEATH" in m[0] or "BIRTH" in m[0]],
          "Sparkplug not touched by the JSON save", sp3)

    print("== one off")
    call("/config/sparkplug", dict(SPB, enabled=False))
    check(wait_state("sparkplug", "off")["state"] == "off" and status("mqtt")["state"] == "connected", "Sparkplug off, JSON goes on")
    check([m for m in sm if "NDEATH" in m[0]], "with an NDEATH")
    call("/config/sparkplug", SPB)
    call("/config/mqtt", dict(JSON, enabled=False))
    check(wait_state("mqtt", "off")["state"] == "off" and wait_state("sparkplug", "online")["state"] == "online", "JSON off, Sparkplug goes on")

    print("== settings saved before the split")
    with open(f"{ETC}/mqtt.json", "w") as f:
        json.dump(dict(JSON, json={"enabled": True}, sparkplug={"enabled": False, "groupId": "old"}), f)
    g = call("/config/mqtt")[1]
    check("fileError" not in g and g["host"] == "127.0.0.1" and len(g["rules"]) == 1 and g["enabled"], "mqtt.json still loads", g.get("fileError"))

    logs = "".join(open(f"{ST}/log/{n}").read() for n in os.listdir(f"{ST}/log"))
    check("Sanitizer" not in logs and "runtime error" not in logs, "no sanitizer reports", logs[-800:])
finally:
    if "stack" in globals() and stack.poll() is None:
        stack.send_signal(signal.SIGTERM)
        stack.wait(10)
    for p in procs:
        if p.poll() is None:
            p.terminate()

print(f"stack: {passed} passed, {failed} failed")
sys.exit(1 if failed else 0)
