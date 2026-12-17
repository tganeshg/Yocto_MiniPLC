#!/usr/bin/env python3
"""MQTT settings REST and the installed publisher on the Pi (design 03 step 5).

Runs a test broker on this PC (mosquitto-native, port 1885 on all interfaces) that
the Pi publishes to, and checks over REST:
  - GET before any save: off, suggested rules (one per tag group), defaults
  - POST rejects bad settings with the field and reason, and saves nothing
  - POST saves (file mode 0600), never returns the password, keeps it when the
    "password" key is left out, clears it with "password": ""
  - the publisher restarts on a save, connects, publishes; /status, the pool
    registers MDCU_SYS_MQT_* and the tags mqtt.* agree
  - broker stopped: state error, reason refused, messages buffered; back: sent
  - Sparkplug B on at the same time with its own broker, login and CA; a save of
    one does not restart the other (more of that on the PC: stack_test.py)
  - switched off: state off
The settings files that were there before (both services) are put back at the end.

Env: PI_IP (default 10.42.0.252), HOST_IP (default: this PC as the Pi sees it).
"""
import json
import os
import socket
import subprocess
import tempfile
import shutil
import sys
import threading
import time
import urllib.error
import urllib.request

PI = os.environ.get("PI_IP", "10.42.0.252")
API = f"http://{PI}/api"
HERE = os.path.dirname(os.path.abspath(__file__))
MQ = os.path.abspath(os.path.join(HERE, "..", "..", "..", "build", "tmp", "sysroots-components", "x86_64",
                                  "mosquitto-native", "usr"))
PORT = int(os.environ.get("MQTT_TEST_PORT", "1885"))
SSH = ["ssh", "-o", "UserKnownHostsFile=/tmp/known_hosts_pi", "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes",
       f"root@{PI}"]
CFG = "/etc/plc/mqtt.json"
passed = failed = 0


def check(cond, what, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"  ok   {what}")
    else:
        failed += 1
        print(f"  FAIL {what} {detail}")


def ssh(cmd, timeout=30):
    return subprocess.run(SSH + [cmd], capture_output=True, text=True, timeout=timeout).stdout


def call(path, body=None):
    req = urllib.request.Request(API + path, data=None if body is None else json.dumps(body).encode(),
                                 method="GET" if body is None else "POST", headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            t = r.read().decode()
            return r.status, json.loads(t) if t else None
    except urllib.error.HTTPError as e:
        t = e.read().decode()
        return e.code, json.loads(t) if t else None


def status():
    return call("/config/mqtt/status")[1]


def wait_state(want, timeout):
    """Until the running publisher reports this state."""
    end = time.time() + timeout
    st = None
    while time.time() < end:
        st = status()
        if st.get("state") == want and st.get("running"):
            return st
        time.sleep(0.5)
    return st


def tags():
    return {t["id"]: t for t in call("/tags/values")[1]["tags"] if t["id"].startswith("mqtt.")}


def regs():
    v = call("/regs?start=62&count=16")[1]["values"]
    return {"flags": v[0], "connected": v[1], "err": v[2], "rules": v[3], "sent": v[6] | v[7] << 16, "buffered": v[8]}


HOST = os.environ.get("HOST_IP") or ssh("echo $SSH_CLIENT").split()[0]
print(f"== Pi {PI}, broker on this PC {HOST}:{PORT}")

# ---- broker and subscriber on this PC -----------------------------------------------
# TLS (step 8): certificates made here, server certificate for this PC's address.
TLS_PORT, MUTUAL_PORT = PORT + 7000, PORT + 7001
CERTS = tempfile.mkdtemp(prefix="mqtt-api-certs-")


def ossl(*a):
    subprocess.run(["openssl", *a], check=True, capture_output=True, cwd=CERTS)


for ca in ("good", "other"):
    ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", f"/CN=test CA {ca}", "-keyout", f"{ca}-ca.key",
         "-out", f"{ca}-ca.pem")
with open(os.path.join(CERTS, "san.ext"), "w") as f:
    f.write(f"subjectAltName=IP:{HOST}\n")
for n, ext in (("server", ["-extfile", "san.ext"]), ("client", [])):
    ossl("req", "-newkey", "rsa:2048", "-nodes", "-subj", f"/CN={n}", "-keyout", f"{n}.key", "-out", f"{n}.csr")
    ossl("x509", "-req", "-in", f"{n}.csr", "-CA", "good-ca.pem", "-CAkey", "good-ca.key", "-CAcreateserial", "-days", "2",
         *ext, "-out", f"{n}.pem")
ossl("genrsa", "-aes128", "-passout", "pass:x", "-out", "locked.key", "2048")
PEM = lambda n: open(os.path.join(CERTS, n)).read()

conf = "/tmp/mqtt-api-test-broker.conf"
with open(conf, "w") as f:
    tls = f"cafile {CERTS}/good-ca.pem\ncertfile {CERTS}/server.pem\nkeyfile {CERTS}/server.key\n"
    f.write(f"per_listener_settings true\npersistence false\n"
            f"listener {PORT} 0.0.0.0\nallow_anonymous true\n"
            f"listener {TLS_PORT} 0.0.0.0\nallow_anonymous true\n{tls}"
            f"listener {MUTUAL_PORT} 0.0.0.0\nallow_anonymous true\n{tls}require_certificate true\n")
broker = None


def broker_start():
    global broker
    broker = subprocess.Popen([MQ + "/sbin/mosquitto", "-c", conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", PORT), 0.2).close()
            return
        except OSError:
            time.sleep(0.1)
    sys.exit("the test broker did not start")


msgs = []
lock = threading.Lock()


def subscribe():
    p = subprocess.Popen([MQ + "/bin/mosquitto_sub", "-h", "127.0.0.1", "-p", str(PORT), "-t", "fxapi/#", "-v"],
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)

    def rd():
        for line in p.stdout:
            with lock:
                msgs.append(line.rstrip("\n"))
    threading.Thread(target=rd, daemon=True).start()
    return p


broker_start()
sub = subscribe()
saved = ssh(f"[ -e {CFG} ] && cat {CFG}")
TLSDIR = "/etc/plc/mqtt"
SPB_FILES = "sparkplug.json sparkplug sparkplug_bdseq"
ssh(f"rm -rf /home/root/spb.bak; mkdir -p /home/root/spb.bak; cd /etc/plc; for f in {SPB_FILES}; do [ -e $f ] && mv $f /home/root/spb.bak/; done;"
    " /etc/init.d/sparkplug-publisher restart >/dev/null 2>&1")
had_tls_dir = ssh(f"[ -d {TLSDIR} ] && echo yes").strip() == "yes"
if had_tls_dir:
    ssh(f"rm -rf /home/root/mqtt-tls.bak; cp -a {TLSDIR} /home/root/mqtt-tls.bak")
ssh(f"rm -rf {TLSDIR}")          # the TLS part starts with no files; the user's come back at the end

try:
    print("== before any save")
    ssh(f"rm -f {CFG}; /etc/init.d/mqtt-publisher restart >/dev/null 2>&1")
    code, g = call("/config/mqtt")
    check(code == 200 and g["saved"] is False and g["enabled"] is False, "GET: not saved, off")
    groups = [r["name"] for r in g["rules"]]
    check("sys" in groups and "plc" in groups and all(r["method"] == "periodic" and r["periodSec"] == 10 for r in g["rules"]),
          "suggested: one periodic 10 s rule per tag group", groups)
    check("mqtt" not in groups, "no rule for the mqtt.* tags themselves")
    check(g["defaults"]["clientId"].startswith("flexidon-") and g["defaults"]["baseTopic"] == "flexidon/" + g["defaults"]["clientId"],
          "defaults: client id from the MAC, base topic", g["defaults"])
    check(g["limits"]["rules"] == 16 and g["limits"]["buffer"] == 1024, "limits")
    check("json" not in g and "sparkplug" not in g, "only the JSON settings here")
    check("password" not in g and g["passwordSet"] is False, "no password")
    st = wait_state("off", 6)
    check(st["state"] == "off" and st["running"] is True, "status: off, publisher running", st)

    print("== bad settings are refused")
    good = {"enabled": True, "host": HOST, "port": PORT, "clientId": "fxapi-pi", "baseTopic": "fxapi",
            "username": "u1", "password": "s3cret!", "keepAliveSec": 10,
            "rules": [{"name": "sys", "method": "periodic", "periodSec": 1, "data": {"tags": ["sys.*", "mqtt.*"]}},
                      {"name": "hot", "method": "leave_range", "control": {"tag": "sys.cpu_temp"}, "low": 0, "high": 30,
                       "data": {"tags": ["sys.cpu_temp"], "registers": [{"start": 62, "count": 16}]}}]}
    for change, field in (({"port": 0}, "port"), ({"baseTopic": "a/#"}, "baseTopic"),
                          ({"rules": [dict(good["rules"][1], low=50, high=40)]}, "rules[0].low"),
                          ({"rules": [dict(good["rules"][0], periodSec=0)]}, "rules[0].periodSec"),
                          ({"rules": [dict(good["rules"][0], method="sometimes")]}, "rules[0].method")):
        code, r = call("/config/mqtt", dict(good, **change))
        check(code == 400 and (r or {}).get("error", "").startswith(field), f"{change} -> 400 \"{(r or {}).get('error')}\"")
    check(ssh(f"[ -e {CFG} ] && echo yes").strip() == "", "nothing saved")

    print("== save")
    i0 = len(msgs)
    code, r = call("/config/mqtt", good)
    check(code == 200 and r["passwordSet"] is True and "password" not in r, "200, passwordSet, no password in the answer")
    check(ssh(f"stat -c %a {CFG}").strip() == "600", "file mode 0600")
    check('"s3cret!"' in ssh(f"cat {CFG}"), "the file has the password")
    code, g = call("/config/mqtt")
    check(g["saved"] and g["clientId"] == "fxapi-pi" and "password" not in g and g["passwordSet"], "GET: saved, no password")

    st = wait_state("connected", 20)
    check(st["state"] == "connected" and st["broker"] == f"{HOST}:{PORT}" and st["clientId"] == "fxapi-pi",
          "publisher restarted and connected", st and {k: st.get(k) for k in ("state", "broker", "err", "errText")})
    time.sleep(3.5)
    with lock:
        got = msgs[i0:]
    check(any(m.startswith("fxapi/status ") and '"online":true' in m for m in got), "status online at the broker")
    data = [json.loads(m.split(" ", 1)[1]) for m in got if m.startswith("fxapi/data/sys ")]
    check(len(data) >= 2 and "sys.cpu_temp" in data[-1]["values"], f"data arrives ({len(data)} on data/sys)")
    check(data and data[-1]["values"].get("mqtt.connected") == {"v": True, "q": "good"}, "it publishes its own mqtt.connected",
          data and data[-1]["values"].get("mqtt.connected"))
    hot = [m for m in got if m.startswith("fxapi/data/hot ")]
    check(len(hot) == 1 and '"start":true' in hot[0] and '"registers":[{"start":62' in hot[0],
          "range rule fired once at start (CPU above 30), with registers", hot[:1])
    st = status()
    check(st["sent"] >= 3 and st["buffered"] == 0 and [x["name"] for x in st["rules"]] == ["sys", "hot"], "status counters",
          {k: st.get(k) for k in ("sent", "buffered", "dropped")})
    rg, tg = regs(), tags()
    check(rg["flags"] & 3 == 3 and rg["connected"] == 1 and rg["rules"] == 2 and rg["err"] == 0, "pool registers", rg)
    check(tg["mqtt.connected"]["value"] is True and tg["mqtt.connected"]["quality"] == "good"
          and tg["mqtt.sent"]["value"] >= 3, "tags mqtt.connected, mqtt.sent",
          {k: (v["value"], v["quality"]) for k, v in tg.items()})

    print("== password kept when left out, cleared with \"\"")
    body = dict(good)
    del body["password"]
    call("/config/mqtt", body)
    check('"s3cret!"' in ssh(f"cat {CFG}"), "left out: kept")
    call("/config/mqtt", dict(good, password=""))
    check('"s3cret!"' not in ssh(f"cat {CFG}") and call("/config/mqtt")[1]["passwordSet"] is False, "\"\": cleared")
    check(wait_state("connected", 20)["state"] == "connected", "connected again after each save")

    print("== broker stopped")
    broker.terminate()
    broker.wait(5)
    st = wait_state("error", 10)
    check(st["state"] == "error" and st["err"] in ("refused", "lost"), "state error with the reason",
          {k: st.get(k) for k in ("state", "err", "errText")})
    time.sleep(3)
    st = status()
    rg, tg = regs(), tags()
    check(st["buffered"] >= 2 and abs(rg["buffered"] - st["buffered"]) <= 2,
          f"messages buffered ({st['buffered']})")
    check(rg["connected"] == 0 and rg["err"] in (2, 6) and tg["mqtt.connected"]["value"] is False, "pool and tag: not connected", rg)
    i0 = len(msgs)
    broker_start()
    sub.terminate()
    sub = subscribe()
    st = wait_state("connected", 30)
    check(st["state"] == "connected", "reconnects")
    time.sleep(3)
    check(status()["buffered"] == 0, "backlog sent")

    print("== TLS: refused uploads")
    tb = dict(good, port=TLS_PORT, tls={"enabled": True, "verifyServer": True})
    for files, want in (({"ca": "hello"}, "tlsFiles.ca: not a PEM certificate"),
                        ({"cert": PEM("client.pem")}, "tlsFiles: the client certificate and its key go together"),
                        ({"cert": PEM("client.pem"), "key": PEM("locked.key")}, "tlsFiles.key: the key has a pass phrase"),
                        ({"key": PEM("client.pem")}, "tlsFiles.key: not a PEM private key"),
                        ({"ca": "x" * 40000}, "tlsFiles.ca: too big")):
        code, r = call("/config/mqtt", dict(tb, tlsFiles=files))
        check(code == 400 and (r or {}).get("error", "").startswith(want), f"{list(files)} -> 400 \"{(r or {}).get('error')}\"")
    check(ssh(f"ls {TLSDIR} 2>/dev/null").strip() == "", "nothing written")

    print("== TLS with our CA")
    i0 = len(msgs)
    code, r = call("/config/mqtt", dict(tb, tlsFiles={"ca": PEM("good-ca.pem")}))
    check(code == 200 and r["tlsFiles"] == {"ca": True, "cert": False, "key": False} and r["tls"]["enabled"], "saved, CA stored",
          (r or {}).get("tlsFiles"))
    check(ssh(f"stat -c '%a %n' {TLSDIR} {TLSDIR}/ca.pem").split() == ["700", TLSDIR, "600", f"{TLSDIR}/ca.pem"], "modes 0700 / 0600")
    st = wait_state("connected", 20)
    check(st["state"] == "connected" and st["broker"] == f"{HOST}:{TLS_PORT}", "connected over TLS",
          {k: st.get(k) for k in ("state", "err", "errText")})
    time.sleep(2.5)
    with lock:
        got = [m for m in msgs[i0:] if m.startswith("fxapi/data/sys ")]
    check(len(got) >= 1, f"data arrives ({len(got)})")
    check("TLS on: CA own, checking" in ssh("tail -n 30 /var/log/mqtt-publisher.log 2>/dev/null || logread 2>/dev/null | tail -n 30"),
          "log says TLS on, checking the broker")

    print("== TLS with the wrong CA")
    call("/config/mqtt", dict(tb, tlsFiles={"ca": PEM("other-ca.pem")}))
    st = wait_state("error", 20)
    check(st.get("err") == "tls" and st.get("errText") == "broker certificate not trusted: check the CA", "error in words",
          {k: st.get(k) for k in ("state", "err", "errText")})
    check(regs()["err"] == 4, "pool reason tls")

    print("== client certificate")
    mb = dict(tb, port=MUTUAL_PORT)
    call("/config/mqtt", dict(mb, tlsFiles={"ca": PEM("good-ca.pem")}))
    st = wait_state("error", 20)
    check(st.get("err") == "tls" and "client certificate" in st.get("errText", ""), "without one: refused, in words", st.get("errText"))
    code, r = call("/config/mqtt", dict(mb, tlsFiles={"cert": PEM("client.pem"), "key": PEM("client.key")}))
    check(code == 200 and r["tlsFiles"] == {"ca": True, "cert": True, "key": True}, "certificate and key stored")
    check("PRIVATE" not in json.dumps(call("/config/mqtt")[1]), "the key is never sent back")
    st = wait_state("connected", 20)
    check(st["state"] == "connected", "connects with it", {k: st.get(k) for k in ("state", "err", "errText")})

    print("== TLS files removed")
    code, r = call("/config/mqtt", dict(good, tlsFiles={"ca": "", "cert": "", "key": ""}))
    check(code == 200 and r["tlsFiles"] == {"ca": False, "cert": False, "key": False}
          and ssh(f"ls {TLSDIR}").strip() == "", "all gone", (r or {}).get("tlsFiles"))
    check(wait_state("connected", 20)["state"] == "connected", "plain again")

    print("== Sparkplug B at the same time, its own settings (design 04)")
    code, g = call("/config/sparkplug")
    check(code == 200 and not g["saved"] and not g["enabled"] and g["defaults"]["clientId"].endswith("-spb")
          and [r["data"]["tags"] for r in g["rules"]] == [["*"]], "not set up, defaults, the default rule (every tag)", g.get("defaults"))
    call("/config/mqtt", dict(good, username="", password=""))
    js = wait_state("connected", 20)
    spb = {"enabled": True, "host": HOST, "port": TLS_PORT, "clientId": "fxapi-spb", "tls": {"enabled": True, "verifyServer": True},
           "groupId": "fxapi", "edgeNodeId": "pi", "username": "u2", "password": "spb-pw", "tlsFiles": {"ca": PEM("good-ca.pem")}}
    for change, field in (({"host": ""}, "host"), ({"groupId": "a/b"}, "groupId"), ({"rules": []}, "rules"),
                          ({"rules": [{"name": "d", "method": "deadband", "data": {"tags": ["*"]}}]}, "rules[0].method"),
                          ({"port": PORT, "tls": {"enabled": False}, "clientId": "fxapi-pi"}, "clientId: JSON")):
        code, r = call("/config/sparkplug", dict(spb, **change))
        check(code == 400 and (r or {}).get("error", "").startswith(field), f"{change} -> 400 \"{(r or {}).get('error')}\"")
    code, r = call("/config/sparkplug", spb)
    check(code == 200 and "password" not in r and r["passwordSet"], "saved", r)
    end = time.time() + 30
    while time.time() < end and call("/config/sparkplug/status")[1].get("state") != "online":
        time.sleep(0.5)
    sp, js2 = call("/config/sparkplug/status")[1], status()
    check(sp["state"] == "online" and sp["broker"] == f"{HOST}:{TLS_PORT}", "online at its own (TLS) broker port",
          {k: sp.get(k) for k in ("state", "err", "errText")})
    check(js2["pid"] == js["pid"] and js2["connects"] == js["connects"] and js2["state"] == "connected", "JSON not restarted, still connected")
    check(ssh("stat -c '%a' /etc/plc/sparkplug.json /etc/plc/sparkplug /etc/plc/sparkplug/ca.pem").split() == ["600", "700", "600"]
          and ssh(f"ls {TLSDIR}").strip() == "", "own files and modes; nothing in the JSON folder")
    v = call("/regs?start=80&count=18")[1]["values"]
    check(v[0] & 3 == 3 and v[1] == 1, "pool SYS+80..: enabled, connected", v)
    call("/config/mqtt", dict(good, qos=0))
    wait_state("connected", 20)
    sp2 = call("/config/sparkplug/status")[1]
    check(sp2["pid"] == sp["pid"] and sp2["connects"] == sp["connects"], "a JSON save does not touch Sparkplug")
    call("/config/sparkplug", dict(spb, enabled=False, tlsFiles={}))

    print("== switched off")
    call("/config/mqtt", dict(good, enabled=False))
    st = wait_state("off", 10)
    rg = regs()
    check(st["state"] == "off" and rg["flags"] & 1 == 0, "state off, enabled flag clear", rg)
finally:
    if saved.strip():
        subprocess.run(SSH + [f"cat > {CFG} && chmod 600 {CFG}"], input=saved, text=True)
    else:
        ssh(f"rm -f {CFG}")
    ssh(f"rm -rf {TLSDIR}" + (f"; mv /home/root/mqtt-tls.bak {TLSDIR}" if had_tls_dir else ""))
    ssh(f"cd /etc/plc && rm -rf {SPB_FILES}; mv /home/root/spb.bak/* /etc/plc/ 2>/dev/null; rm -rf /home/root/spb.bak;"
        " /etc/init.d/sparkplug-publisher restart >/dev/null 2>&1")
    ssh("/etc/init.d/mqtt-publisher restart >/dev/null 2>&1")
    print("(put the MQTT settings back)")
    shutil.rmtree(CERTS, ignore_errors=True)
    sub.terminate()
    if broker.poll() is None:
        broker.terminate()
    os.remove(conf)

print(f"mqtt api: {passed} passed, {failed} failed")
print("ALL PASS" if not failed else "FAILED")
sys.exit(1 if failed else 0)
