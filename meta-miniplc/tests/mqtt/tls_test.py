#!/usr/bin/env python3
"""TLS (design 03 step 8): the real mqtt-publisher against the test broker with
TLS listeners, certificates made here with openssl.

  tls_test.py PUBLISHER MOSQUITTO_BIN_DIR WORKDIR

PUBLISHER must be built with -DMQC_TLS_DIR=WORKDIR/tls. Broker listeners: TLS
(server certificate for IP 127.0.0.1 from CA "good"), TLS that requires a client
certificate, and plain (for the subscriber, and to try TLS against it).
Checks per case: connects or not, and the reason in the status file in words.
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

PUB, MQBIN, WORK = sys.argv[1:4]
BROKER = os.path.join(MQBIN, "..", "sbin", "mosquitto")
SUB = os.path.join(MQBIN, "mosquitto_sub")
TLS = os.path.join(WORK, "tls")              # what the publisher reads
CERTS = os.path.join(WORK, "certs")          # all made here
passed = failed = 0


def check(cond, what, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"  ok   {what}")
    else:
        failed += 1
        print(f"  FAIL {what} {detail}")


def ossl(*a):
    subprocess.run(["openssl", *a], check=True, capture_output=True, cwd=CERTS)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


# ---- certificates --------------------------------------------------------------------
shutil.rmtree(CERTS, ignore_errors=True)
os.makedirs(CERTS)
for ca in ("good", "other"):
    ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", f"/CN=test CA {ca}",
         "-keyout", f"{ca}-ca.key", "-out", f"{ca}-ca.pem")
with open(os.path.join(CERTS, "san.ext"), "w") as f:
    f.write("subjectAltName=IP:127.0.0.1\n")
ossl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=127.0.0.1", "-keyout", "server.key", "-out", "server.csr")
ossl("x509", "-req", "-in", "server.csr", "-CA", "good-ca.pem", "-CAkey", "good-ca.key", "-CAcreateserial", "-days", "2",
     "-extfile", "san.ext", "-out", "server.pem")
ossl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=flexidon-test", "-keyout", "client.key", "-out", "client.csr")
ossl("x509", "-req", "-in", "client.csr", "-CA", "good-ca.pem", "-CAkey", "good-ca.key", "-CAcreateserial", "-days", "2",
     "-out", "client.pem")
ossl("genrsa", "-out", "wrong.key", "2048")
C = lambda n: os.path.join(CERTS, n)

# ---- broker -----------------------------------------------------------------------------
P_TLS, P_MUTUAL, P_PLAIN = free_port(), free_port(), free_port()
conf = os.path.join(WORK, "tls-broker.conf")
with open(conf, "w") as f:
    f.write(f"per_listener_settings true\n"
            f"listener {P_PLAIN} 127.0.0.1\nallow_anonymous true\n"
            f"listener {P_TLS} 127.0.0.1\nallow_anonymous true\n"
            f"cafile {C('good-ca.pem')}\ncertfile {C('server.pem')}\nkeyfile {C('server.key')}\n"
            f"listener {P_MUTUAL} 127.0.0.1\nallow_anonymous true\n"
            f"cafile {C('good-ca.pem')}\ncertfile {C('server.pem')}\nkeyfile {C('server.key')}\n"
            f"require_certificate true\n")
blog = open(os.path.join(WORK, "tls-broker.log"), "w")
broker = subprocess.Popen([BROKER, "-c", conf], stdout=blog, stderr=blog)
time.sleep(0.7)
check(broker.poll() is None, "broker with TLS listeners runs", open(os.path.join(WORK, "tls-broker.log")).read()[-300:])

msgs = []
lock = threading.Lock()
sub = subprocess.Popen([SUB, "-h", "127.0.0.1", "-p", str(P_PLAIN), "-t", "tls/#", "-v"], stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL, text=True)


def rd():
    for line in sub.stdout:
        with lock:
            msgs.append(line.strip())


threading.Thread(target=rd, daemon=True).start()
time.sleep(0.3)

STATUS = os.path.join(WORK, "tls-status.json")
CFG = os.path.join(WORK, "tls-mqtt.json")
LOG = os.path.join(WORK, "tls-publisher.log")


def run(name, port, files, verify=True, host="127.0.0.1", want="connected", timeout=8):
    """Start the publisher with these TLS files, wait for want or an error, stop it."""
    shutil.rmtree(TLS, ignore_errors=True)
    os.makedirs(TLS)
    for dst, src in files.items():
        shutil.copy(C(src), os.path.join(TLS, dst))
    with open(CFG, "w") as f:
        json.dump({"enabled": True, "host": host, "port": port, "clientId": f"tls-{name}", "baseTopic": f"tls/{name}",
                   "keepAliveSec": 5, "tls": {"enabled": True, "verifyServer": verify},
                   "rules": [{"name": "t", "method": "periodic", "periodSec": 1, "data": {"registers": [{"start": 0, "count": 1}]}}]}, f)
    if os.path.exists(STATUS):
        os.remove(STATUS)
    i0 = len(msgs)
    log = open(LOG, "a")
    log.write(f"--- {name}\n")
    log.flush()
    p = subprocess.Popen([PUB, "--config", CFG, "--status", STATUS], stdout=log, stderr=log)
    st = {}
    end = time.time() + timeout
    while time.time() < end:
        try:
            st = json.load(open(STATUS))
        except (OSError, ValueError):
            st = {}
        if st.get("state") == want or (want == "connected" and st.get("state") == "error"):
            break
        time.sleep(0.2)
    if st.get("state") == "connected":
        time.sleep(1.5)
    p.send_signal(signal.SIGTERM)
    p.wait(8)
    log.close()
    with lock:
        got = [m for m in msgs[i0:] if m.startswith(f"tls/{name}/data/")]
    return st, got


print("== TLS, server checked against our CA")
st, got = run("ok", P_TLS, {"ca.pem": "good-ca.pem"})
check(st.get("state") == "connected", "connects", {k: st.get(k) for k in ("state", "err", "errText")})
check(len(got) >= 1, f"data arrives through TLS ({len(got)})")

print("== wrong CA")
st, _ = run("wrongca", P_TLS, {"ca.pem": "other-ca.pem"})
check(st.get("state") == "error" and st.get("err") == "tls" and st.get("errText") == "broker certificate not trusted: check the CA",
      "refused, in words", {k: st.get(k) for k in ("state", "err", "errText")})

print("== no CA of our own: the system store does not know the test CA")
st, _ = run("sysca", P_TLS, {})
check(st.get("err") == "tls" and "not trusted" in st.get("errText", ""), "refused", st.get("errText"))

print("== wrong CA but checking switched off")
st, got = run("noverify", P_TLS, {"ca.pem": "other-ca.pem"}, verify=False)
check(st.get("state") == "connected" and got, "connects anyway (the page warns about this)", st.get("errText"))

print("== host name not in the certificate")
st, _ = run("host", P_TLS, {"ca.pem": "good-ca.pem"}, host="localhost")
check(st.get("err") == "tls" and st.get("errText") == "broker certificate is not for this host name", "refused, in words",
      st.get("errText"))

print("== broker wants a client certificate")
st, _ = run("nocert", P_MUTUAL, {"ca.pem": "good-ca.pem"})
check(st.get("state") == "error" and st.get("err") in ("tls", "lost"), "refused", {k: st.get(k) for k in ("err", "errText")})
check("client certificate" in st.get("errText", "") or "handshake" in st.get("errText", ""), "the reason mentions the client certificate",
      st.get("errText"))
st, got = run("cert", P_MUTUAL, {"ca.pem": "good-ca.pem", "cert.pem": "client.pem", "key.pem": "client.key"})
check(st.get("state") == "connected" and got, "with the client certificate: connects", st.get("errText"))

print("== client key that does not belong to the certificate")
st, _ = run("wrongkey", P_MUTUAL, {"ca.pem": "good-ca.pem", "cert.pem": "client.pem", "key.pem": "wrong.key"})
check(st.get("err") == "tls" and st.get("errText") == "client key does not match the client certificate", "refused, in words",
      st.get("errText"))

print("== certificate without key")
st, _ = run("halfcert", P_MUTUAL, {"ca.pem": "good-ca.pem", "cert.pem": "client.pem"}, want="error")
check(st.get("err") == "tls" and st.get("errText") == "client certificate without its key" and st.get("connects") == 0,
      "not even tried, in words", {k: st.get(k) for k in ("errText", "connects")})

print("== TLS against a plain port")
st, _ = run("plain", P_PLAIN, {"ca.pem": "good-ca.pem"})
check(st.get("state") == "error" and st.get("err") == "tls" and st.get("errText") == "TLS handshake failed: does this port use TLS?",
      "refused, in words", {k: st.get(k) for k in ("err", "errText")})

text = open(LOG).read()
check("runtime error" not in text and "Sanitizer" not in text, "no sanitizer reports", text[-500:])
sub.terminate()
broker.terminate()
print(f"tls: {passed} passed, {failed} failed")
if failed:
    print("--- publisher log ---\n" + text[-2500:])
sys.exit(1 if failed else 0)
