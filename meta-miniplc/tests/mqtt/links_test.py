#!/usr/bin/env python3
"""Two links in one process (design 04 step 1): JSON and Sparkplug B each get their
own connection, so one broker connection failing must not hold up the other.

  links_test.py LINK_TOOL MOSQUITTO_BIN_DIR WORKDIR

link_tool runs two links (client ids fxlink and fxlink2). Part 1: both to the same
broker. Part 2: link 2 to a second broker, which is stopped and started while both
links keep getting data. Checks: both connected with their own status and meta,
the data of each arrives in order, link 1 does not notice link 2's outage, link 2
buffers and sends its backlog afterwards, the two do not retry in the same instant,
a clean stop publishes both "offline" messages.
"""
import os
import socket
import subprocess
import sys
import threading
import time

TOOL, MQBIN, WORK = sys.argv[1:4]
BROKER = os.path.join(MQBIN, "..", "sbin", "mosquitto")
SUB = os.path.join(MQBIN, "mosquitto_sub")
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


class Broker:
    def __init__(self, name):
        self.port = free_port()
        self.conf = os.path.join(WORK, f"links-{name}.conf")
        with open(self.conf, "w") as f:
            f.write(f"listener {self.port} 127.0.0.1\nallow_anonymous true\npersistence false\n")
        self.p = None

    def start(self):
        self.p = subprocess.Popen([BROKER, "-c", self.conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(50):
            try:
                socket.create_connection(("127.0.0.1", self.port), 0.2).close()
                return
            except OSError:
                time.sleep(0.05)
        raise RuntimeError("broker did not start")

    def stop(self):
        self.p.terminate()
        self.p.wait(10)


msgs = []
lock = threading.Lock()


def subscribe(port, topic):
    p = subprocess.Popen([SUB, "-h", "127.0.0.1", "-p", str(port), "-q", "1", "-t", topic, "-F", "%t\t%p"],
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)

    def rd():
        for line in p.stdout:
            t, _, pl = line.rstrip("\n").partition("\t")
            with lock:
                msgs.append((time.time(), t, pl))
    threading.Thread(target=rd, daemon=True).start()
    time.sleep(0.3)
    return p


def ns(topic, i=0):
    with lock:
        return [int(m[2][5:-1]) for m in msgs[i:] if m[1] == topic]


def got(topic, i=0):
    with lock:
        return [m[2] for m in msgs[i:] if m[1] == topic]


def mark():
    with lock:
        return len(msgs)


class Tool:
    def __init__(self, port, port2):
        self.p = subprocess.Popen([TOOL, "127.0.0.1", str(port), "t/a", "5", str(port2)], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=open(os.path.join(WORK, "links.log"), "a"), text=True)
        assert self.p.stdout.readline().startswith("ok"), "link_tool did not start"

    def cmd(self, c):
        self.p.stdin.write(c + "\n")
        self.p.stdin.flush()
        return self.p.stdout.readline().strip()

    def status(self, k=1):
        v = self.cmd("status" if k == 1 else "status2").split()
        return {"connected": v[0] == "1", "buffered": int(v[1]), "sent": int(v[2]), "connects": int(v[4]), "err": v[5]}

    def wait(self, k, want, timeout):
        end = time.time() + timeout
        while time.time() < end:
            if self.status(k)["connected"] == want:
                return True
            time.sleep(0.1)
        return False

    def quit(self):
        r = self.cmd("quit")
        self.p.wait(10)
        return r


def wait_n(topic, i, n, timeout):
    end = time.time() + timeout
    while time.time() < end:
        if len(ns(topic, i)) >= n:
            return True
        time.sleep(0.1)
    return False


A, B = "t/a/data/t", "t/a2/data/t"

print("== two links to the same broker")
b1 = Broker("one")
b1.start()
sub1 = subscribe(b1.port, "t/#")
t = Tool(b1.port, b1.port)
check(t.wait(1, True, 5) and t.wait(2, True, 5), "both connected")
time.sleep(0.5)
check(got("t/a/status") == ['{"online":true}'] and got("t/a2/status") == ['{"online":true}'], "each its own status")
check(got("t/a/meta") == ['{"meta":1}'] and got("t/a2/meta") == ['{"meta":1}'], "each its own meta")
i0 = mark()
t.cmd("push 40")
t.cmd("push2 40")
check(wait_n(A, i0, 40, 10) and wait_n(B, i0, 40, 10), "40 messages each")
check(ns(A, i0) == list(range(1, 41)) and ns(B, i0) == list(range(1, 41)), "each in order, nothing mixed up")
check(t.status(1)["sent"] == 40 and t.status(2)["sent"] == 40, "counted per link")
i0 = mark()
check(t.quit() == "ok", "clean stop")
time.sleep(0.5)
check(got("t/a/status", i0) == ['{"online":false}'] and got("t/a2/status", i0) == ['{"online":false}'], "both say offline")
sub1.terminate()
b1.stop()

print("== link 2's broker goes away")
msgs.clear()
b1 = Broker("one")
b2 = Broker("two")
b1.start()
b2.start()
s1 = subscribe(b1.port, "t/#")
s2 = subscribe(b2.port, "t/#")
t = Tool(b1.port, b2.port)
check(t.wait(1, True, 5) and t.wait(2, True, 5), "both connected, to different brokers")
i0 = mark()
t.cmd("push 10")
t.cmd("push2 10")
check(wait_n(A, i0, 10, 5) and wait_n(B, i0, 10, 5), "both send")
s2.terminate()
b2.stop()
check(t.wait(2, False, 10), "link 2 sees the outage", t.status(2))
c1 = t.status(1)["connects"]
i1 = mark()
t0 = time.time()
for k in range(5):
    t.cmd("push 10")
    t.cmd("push2 10")
    time.sleep(1)
st1, st2 = t.status(1), t.status(2)
check(st1["connected"] and st1["connects"] == c1 and st2["connected"] is False, "link 1 stays connected",
      (st1, st2))
check(wait_n(A, i1, 50, 5) and ns(A, i1) == list(range(11, 61)), "link 1 delivered all 50 during the outage, in order",
      ns(A, i1)[:5])
check(st2["buffered"] == 50 and st2["err"] in ("refused", "lost"), f"link 2 holds 50 ({st2['buffered']}), reason {st2['err']}")
b2.start()
s2 = subscribe(b2.port, "t/#")
i2 = mark()
check(t.wait(2, True, 70), "link 2 reconnects")
check(wait_n(B, i2, 50, 15) and ns(B, i2) == list(range(11, 61)), "link 2's backlog arrives, in order", ns(B, i2)[:5])
check(t.status(1)["connects"] == c1, "link 1 never reconnected")

print("== both brokers away: the two retries are not at the same instant")
b1.stop()
b2.stop()
time.sleep(4)
b1.start()
b2.start()
ta = tb = None
end = time.time() + 70
while time.time() < end and (ta is None or tb is None):
    if ta is None and t.status(1)["connected"]:
        ta = time.time()
    if tb is None and t.status(2)["connected"]:
        tb = time.time()
    time.sleep(0.05)
check(ta and tb and abs(ta - tb) >= 0.3, f"reconnects {abs((ta or 0) - (tb or 0)):.2f} s apart (link 2 waits 0.5 s more)")
check(t.quit() == "ok", "clean stop")
for p in (s1, s2):
    p.terminate()
b1.stop()
b2.stop()
log = open(os.path.join(WORK, "links.log")).read()
check("Sanitizer" not in log and "runtime error" not in log, "no sanitizer reports", log[-400:])
check("[fxlink2]" in log and "[fxlink]" in log, "log lines name their link")
print(f"links: {passed} passed, {failed} failed")
sys.exit(1 if failed else 0)
