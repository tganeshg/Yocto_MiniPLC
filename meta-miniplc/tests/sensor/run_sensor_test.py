#!/usr/bin/env python3
"""DHT11 sensor on the Pi, end to end: kernel driver (overlay dht11), sensor-reader,
tags io.temp1 / io.rh1 over REST and the pool registers 5100 / 5101, with faults:
the reader stopped, the kernel driver unbound. Everything is put back at the end.

Needs the sensor wired (DATA on GPIO4 = pin 7, VCC 3.3 V, GND) and passwordless SSH.
    PI_IP=10.42.0.253 python3 meta-miniplc/tests/sensor/run_sensor_test.py   (~4 min)
"""
import json, os, subprocess, sys, time, urllib.request

PI = os.environ.get("PI_IP", "10.42.0.252")
SSH = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=8"] + os.environ.get("SSH_OPTS", "").split() + [f"root@{PI}"]
DRV = "/sys/bus/platform/drivers/dht11"
fails = 0


def check(name, ok, detail=""):
    global fails
    print(f"  {'ok  ' if ok else 'FAIL'} {name}" + ("" if ok else f"  {detail}"))
    fails += not ok
    return ok


def ssh(cmd):
    return subprocess.run(SSH + [cmd], capture_output=True, text=True, timeout=60).stdout.strip()


def get(path):
    with urllib.request.urlopen(f"http://{PI}/api{path}", timeout=8) as r:
        return json.load(r)


def tag(tid):
    return next((t for t in get(f"/tags/values?prefix={tid}")["tags"] if t["id"] == tid), None)


def wait_for(fn, sec):
    end = time.time() + sec
    while time.time() < end:
        try:
            if fn():
                return True
        except Exception:
            pass
        time.sleep(1)
    return False


def good():
    return tag("io.temp1")["quality"] == "good" and tag("io.rh1")["quality"] == "good"


def main():
    print(f"-- kernel and service on {PI}")
    dev = ssh("for d in /sys/bus/iio/devices/iio:device*; do grep -q ^dht11 $d/name 2>/dev/null && echo $d; done")
    check("overlay: an IIO device named dht11", dev.startswith("/sys/bus/iio/devices/iio:device"), dev)
    check("sensor-reader running", ssh("kill -0 $(cat /run/sensor-reader.pid) 2>/dev/null && echo yes") == "yes")
    pol = ssh("for p in $(pidof sensor-reader); do cut -d' ' -f41 /proc/$p/stat; done | sort -u")
    check("not real-time: normal scheduling (policy 0)", pol == "0", pol)

    print("-- readings")
    if not check("both tags good within 30 s", wait_for(good, 30), (tag("io.temp1"), tag("io.rh1"))):
        print(ssh("tail -5 /var/log/sensor-reader.log; dmesg | grep -i dht | tail -3"))
        return
    t, h = tag("io.temp1"), tag("io.rh1")
    print(f"       temperature {t['value']:.1f} °C, humidity {h['value']:.1f} %RH")
    check("values a DHT11 can give (0..50 °C, 5..95 %RH)", 0 <= t["value"] <= 50 and 5 <= h["value"] <= 95, (t, h))
    regs = get("/regs?start=5100&count=2")["values"]
    check("pool registers 5100, 5101 hold the raw tenths", abs(regs[0] - t["raw"]) <= 10 and abs(regs[1] - h["raw"]) <= 10, (regs, t["raw"], h["raw"]))

    ages, bad = [], 0
    for _ in range(20):                       # 30 s: one read every 2 s, a few may fail
        time.sleep(1.5)
        v = tag("io.temp1")
        ages.append(v["ageMs"])
        bad += v["quality"] != "good"
    check("good for 30 s (a missed read is no fault)", bad == 0, ages)
    check("fresh: age under 10 s throughout", max(ages) < 10000, max(ages))
    print(f"       oldest value seen {max(ages) / 1000:.1f} s (a read every 2 s; more means reads were missed)")

    print("-- fault: reader stopped")
    try:
        ssh("/etc/init.d/sensor-reader stop")
        check("stale after 45 s, value kept", wait_for(lambda: tag("io.temp1")["quality"] == "stale", 60), tag("io.temp1"))
    finally:
        ssh("/etc/init.d/sensor-reader start")
    check("good again after start", wait_for(good, 20), tag("io.temp1"))

    print("-- fault: sensor driver gone")
    name = os.path.basename(ssh(f"readlink -f {dev}/.. 2>/dev/null")) or "dht11@4"
    try:
        ssh(f"echo {name} > {DRV}/unbind")
        check("bad, no-connection, within 40 s", wait_for(lambda: tag("io.temp1")["quality"] == "bad" and tag("io.temp1")["reason"] == "no-connection", 40),
              tag("io.temp1"))
    finally:
        ssh(f"[ -e {DRV}/{name} ] || echo {name} > {DRV}/bind")
    check("driver back, good again", wait_for(good, 30), tag("io.temp1"))
    check("log tells both", ssh("grep -c 'failed in a row\\|reading again' /var/log/sensor-reader.log") not in ("", "0"))


if __name__ == "__main__":
    main()
    print("ALL PASS" if not fails else f"{fails} FAILED")
    sys.exit(1 if fails else 0)
