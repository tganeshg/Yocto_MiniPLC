#!/usr/bin/env python3
"""Broker outages (design 03 step 3): the real link and 1024-message queue
(link_tool) against the test broker, which is stopped, restarted and killed.

  outage_test.py LINK_TOOL MOSQUITTO_BIN_DIR WORKDIR

The subscriber has a stored session (QoS 1, clean session off) and the broker
saves its state, so nothing is lost on the subscriber's side while the broker
restarts: whatever is missing was lost by the publisher.
Checks: rate limit, backlog after 100 messages, 1500 messages (476 dropped, the
newest 1024 kept), broker killed in mid-backlog (no loss, order), status/meta
before the backlog, a clean stop while the broker is unreachable.
"""
import os
import signal
import socket
import subprocess
import sys
import threading
import time

TOOL, MQBIN, WORK = sys.argv[1:4]
BROKER = os.path.join(MQBIN, "..", "sbin", "mosquitto")
SUB = os.path.join(MQBIN, "mosquitto_sub")
BASE = "test/out"
passed = failed = 0


def check(cond, what, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"  ok   {what}")
    else:
        failed += 1
        print(f"  FAIL {what} {detail}")


s = socket.socket()
s.bind(("127.0.0.1", 0))
PORT = s.getsockname()[1]
s.close()
DB = os.path.join(WORK, "broker-db")
os.makedirs(DB, exist_ok=True)
for f in os.listdir(DB):
    os.remove(os.path.join(DB, f))
conf = os.path.join(WORK, "outage-broker.conf")
with open(conf, "w") as f:
    f.write(f"listener {PORT} 127.0.0.1\nallow_anonymous true\npersistence true\npersistence_location {DB}/\n"
            "autosave_interval 1\nautosave_on_changes true\nmax_queued_messages 5000\n")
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


msgs = []          # (time, topic, payload)
lock = threading.Lock()


def reader(p):
    for line in p.stdout:
        t, _, pl = line.rstrip("\n").partition("\t")
        with lock:
            msgs.append((time.time(), t, pl))


def subscribe():
    p = subprocess.Popen([SUB, "-h", "127.0.0.1", "-p", str(PORT), "-c", "-i", "fxsub", "-q", "1", "-t", BASE + "/#",
                          "-F", "%t\t%p"], stdout=subprocess.PIPE, text=True)
    threading.Thread(target=reader, args=(p,), daemon=True).start()
    return p


def data_ns(i=0):
    with lock:
        return [int(m[2][5:-1]) for m in msgs[i:] if m[1] == BASE + "/data/t"]


def mark():
    with lock:
        return len(msgs)


def wait_data(i, count, timeout):
    end = time.time() + timeout
    while time.time() < end:
        if len(set(data_ns(i))) >= count:
            return True
        time.sleep(0.1)
    return False


broker_start()
sub = subscribe()
time.sleep(0.5)
tool = subprocess.Popen([TOOL, "127.0.0.1", str(PORT), BASE], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                        stderr=open(os.path.join(WORK, "link.log"), "w"), text=True)
assert tool.stdout.readline().startswith("ok"), "link_tool did not start"


def cmd(c):
    tool.stdin.write(c + "\n")
    tool.stdin.flush()
    return tool.stdout.readline().strip()


def status():
    v = cmd("status").split()
    return {"connected": v[0] == "1", "buffered": int(v[1]), "sent": int(v[2]), "dropped": int(v[3]),
            "connects": int(v[4]), "err": v[5]}


def wait_connected(want, timeout):
    end = time.time() + timeout
    while time.time() < end:
        if status()["connected"] == want:
            return True
        time.sleep(0.1)
    return False


def in_order(ns):
    """First appearances strictly increasing; returns (ok, duplicates)."""
    seen, last, ok = set(), 0, True
    for n in ns:
        if n in seen:
            continue
        seen.add(n)
        ok &= n > last
        last = n
    return ok, len(ns) - len(seen)


check(wait_connected(True, 5), "connects")

print("== connected: 50 messages, at most 20 per second")
i = mark()
t0 = time.time()
cmd("push 50")
check(wait_data(i, 50, 10), "all 50 arrive")
ns = data_ns(i)
dt = time.time() - t0
check(ns == list(range(1, 51)), "in order, no repeats", ns[:10])
check(dt >= 2.2, f"took {dt:.1f} s (20/s would be 2.5 s)")
st = status()
check(st["buffered"] == 0 and st["sent"] == 50 and st["dropped"] == 0, "status: none left, 50 sent", st)

print("== broker stopped for 100 messages")
broker_stop()
check(wait_connected(False, 5), "notices the broker is gone")
st0 = status()
check(st0["err"] in ("lost", "refused"), "reason given", st0)
cmd("push 100")
st = status()
check(st["buffered"] == 100 and st["dropped"] == 0, "100 held, none dropped", st)
time.sleep(2)
i = mark()
broker_start()
check(wait_connected(True, 20), "reconnects")
check(wait_data(i, 100, 15), "all 100 arrive")
ns = data_ns(i)
ok, dup = in_order(ns)
check(ok and set(ns) == set(range(51, 151)), "51..150, oldest first", ns[:5])
check(dup == 0, f"no repeats ({dup})")
with lock:
    topics = [m[1] for m in msgs[i:]]
first_data = topics.index(BASE + "/data/t") if BASE + "/data/t" in topics else len(topics)
check(BASE + "/status" in topics[:first_data] and BASE + "/meta" in topics[:first_data], "status and meta before the backlog",
      topics[:4])
st = status()
check(st["buffered"] == 0 and st["sent"] == 150 and st["connects"] == st0["connects"] + 1, "status after", st)

print("== broker stopped for 1500 messages")
broker_stop()
check(wait_connected(False, 5), "notices the broker is gone")
cmd("push 1500")
st = status()
check(st["buffered"] == 1024 and st["dropped"] == 476, "1024 kept, exactly 476 dropped", st)
i = mark()
broker_start()
check(wait_connected(True, 20), "reconnects")
t0 = time.time()
check(wait_data(i, 1024, 75), "1024 arrive")
dt = time.time() - t0
ns = data_ns(i)
ok, dup = in_order(ns)
check(ok and set(ns) == set(range(150 + 477, 150 + 1501)), f"the newest 1024 ({150 + 477}..{150 + 1500}) in order",
      (ns[:3], ns[-3:], len(set(ns))))
check(dup == 0, f"no repeats ({dup})")
check(dt >= 1024 / 20 - 3, f"backlog took {dt:.0f} s (20/s: 51 s)")
st = status()
check(st["buffered"] == 0 and st["dropped"] == 476 and st["sent"] == 150 + 1024, "status after", st)

print("== broker killed in mid-backlog")
broker_stop()
wait_connected(False, 5)
cmd("push 300")
i = mark()
broker_start()
wait_connected(True, 20)
wait_data(i, 100, 15)
broker_stop(signal.SIGKILL)
got_before = len(set(data_ns(i)))
check(100 <= got_before < 300, f"killed after {got_before}")
time.sleep(1)
broker_start()
check(wait_connected(True, 20), "reconnects")
check(wait_data(i, 300, 30), "all 300 arrive in the end")
ns = data_ns(i)
ok, dup = in_order(ns)
want = set(range(1651, 1951))
check(want <= set(ns), "none lost", sorted(want - set(ns))[:10])
check(ok, "in order (repeats aside)")
check(dup <= 20, f"repeats only of messages in flight at the kill ({dup}, at most 20)")
st = status()
check(st["buffered"] == 0 and st["dropped"] == 476, "status after", st)

print("== clean stop")
i = mark()
t0 = time.time()
r = cmd("quit")
check(r == "ok" and tool.wait(5) == 0, f"stops ({time.time() - t0:.1f} s)")
time.sleep(0.3)
with lock:
    offl = [m for m in msgs[i:] if m[1] == BASE + "/status" and '"online":false' in m[2]]
check(offl, "publishes offline")

print("== clean stop while the broker is unreachable")
for host, what in (("127.0.0.1", "refused"), ("10.255.255.1", "no answer")):
    p = subprocess.Popen([TOOL, host, str(PORT if host == "127.0.0.1" else 1883), BASE], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    p.stdout.readline()
    if host == "127.0.0.1":
        broker_stop()
    time.sleep(2.5)
    t0 = time.time()
    p.stdin.write("quit\n")
    p.stdin.flush()
    try:
        rc = p.wait(5)
    except subprocess.TimeoutExpired:
        p.kill()
        rc = None
    check(rc == 0 and time.time() - t0 < 1.5, f"{what}: stops in {time.time() - t0:.1f} s", rc)

print("== a broker that never answers: timeout after the keep-alive")
p = subprocess.Popen([TOOL, "10.255.255.1", "1883", BASE, "5"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=subprocess.PIPE, text=True)
p.stdout.readline()
time.sleep(7.5)
p.stdin.write("status\n")
p.stdin.flush()
v = p.stdout.readline().split()
check(v and v[0] == "0" and v[5] == "timeout", "reason: timeout", v)
p.stdin.write("quit\n")
p.stdin.flush()
err = p.communicate(timeout=5)[1]
check("no answer from the broker" in err, "logged as no answer", err[-300:])

text = open(os.path.join(WORK, "link.log")).read()
check("runtime error" not in text and "Sanitizer" not in text, "no sanitizer reports", text[-600:])
sub.terminate()
if broker.poll() is None:
    broker_stop()
print(f"outage: {passed} passed, {failed} failed")
if failed:
    print("--- link log ---\n" + text[-2000:])
sys.exit(1 if failed else 0)
