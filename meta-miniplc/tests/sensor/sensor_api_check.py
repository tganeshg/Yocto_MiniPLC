#!/usr/bin/env python3
"""Checks for run_host_test.sh: sensor-reader with a fake dht11 IIO directory, read
back over REST. Usage: sensor_api_check.py BASE_URL IIO_DIR"""
import json, os, shutil, sys, time, urllib.request

BASE, IIO = sys.argv[1], sys.argv[2]
DEV = os.path.join(IIO, "iio:device0")
fails = 0


def check(name, ok, detail=""):
    global fails
    print(f"  {'ok  ' if ok else 'FAIL'} {name}" + ("" if ok else f"  {detail}"))
    fails += not ok


def get(path):
    with urllib.request.urlopen(BASE + "/api" + path, timeout=5) as r:
        return json.load(r)


def tag(tid):
    return next((t for t in get(f"/tags/values?prefix={tid}")["tags"] if t["id"] == tid), None)


def wait_for(fn, sec=6):
    end = time.time() + sec
    while time.time() < end:
        try:
            if fn():
                return True
        except Exception:
            pass
        time.sleep(0.2)
    return False


def sensor(dev=DEV, name="dht11@4", temp="23400", rh="45000"):
    os.makedirs(dev, exist_ok=True)
    for f, v in (("name", name), ("in_temp_input", temp), ("in_humidityrelative_input", rh)):
        p = os.path.join(dev, f)
        if os.path.isdir(p):
            os.rmdir(p)
        if v is None:
            if os.path.exists(p):
                os.unlink(p)
            continue
        with open(p, "w") as fh:
            fh.write(v + "\n")


def regs():
    return get("/regs?start=5100&count=2")["values"]


print("-- tags")
check("firmware up", wait_for(lambda: get("/tags/values") is not None, 30))
t = {x["id"]: x for x in get("/tags")["tags"]}
check("io.temp1 and io.rh1 are tags", {"io.temp1", "io.rh1"} <= set(t), sorted(t)[:10])
if "io.temp1" in t:
    a, b = t["io.temp1"], t["io.rh1"]
    check("types, units, addresses", (a.get("type"), a.get("unit"), a.get("address"), b.get("type"), b.get("unit"), b.get("address"))
          == ("i16", "°C", 5100, "u16", "%RH", 5101), (a, b))

print("-- no sensor")
check("no device: bad, no-connection", wait_for(lambda: tag("io.temp1")["quality"] == "bad" and tag("io.temp1")["reason"] == "no-connection"), tag("io.temp1"))

print("-- readings")
sensor()
check("23.4 °C, 45.0 %RH, good", wait_for(lambda: tag("io.temp1")["quality"] == "good" and abs(tag("io.temp1")["value"] - 23.4) < 1e-6
                                            and abs(tag("io.rh1")["value"] - 45.0) < 1e-6), (tag("io.temp1"), tag("io.rh1")))
check("pool registers 5100, 5101 = 234, 450", regs() == [234, 450], regs())
sensor(temp="-5260", rh="99960")
check("-5.3 °C (rounded), 100.0 %RH", wait_for(lambda: abs(tag("io.temp1")["value"] + 5.3) < 1e-6 and abs(tag("io.rh1")["value"] - 100.0) < 1e-6),
      (tag("io.temp1"), tag("io.rh1")))
check("negative is two's complement in the pool", regs() == [65536 - 53, 1000], regs())
sensor(temp="26049", rh="40050")
check("26.0 °C, 40.1 %RH", wait_for(lambda: abs(tag("io.temp1")["value"] - 26.0) < 1e-6 and abs(tag("io.rh1")["value"] - 40.1) < 1e-6),
      (tag("io.temp1"), tag("io.rh1")))

print("-- a missed read is not a fault")
p = os.path.join(DEV, "in_temp_input")
os.unlink(p); os.mkdir(p)          # reading a directory fails like a bad read
time.sleep(1.5)                    # about 10 tries 125 ms apart, fewer than 25
sensor(temp="26049", rh="40050")
v = tag("io.temp1")
check("still good after about 10 failed reads", v["quality"] == "good", v)

print("-- dead sensor")
os.unlink(p); os.mkdir(p)
check("bad after 25 failed reads, value kept", wait_for(lambda: tag("io.temp1")["quality"] == "bad"), tag("io.temp1"))
v = tag("io.temp1")
check("reason no-connection, last value 26.0 kept", v["reason"] == "no-connection" and abs(v["value"] - 26.0) < 1e-6, v)
check("humidity bad too", tag("io.rh1")["quality"] == "bad", tag("io.rh1"))
sensor(temp="21000", rh="50000")
check("good again when it reads", wait_for(lambda: tag("io.temp1")["quality"] == "good" and abs(tag("io.temp1")["value"] - 21.0) < 1e-6), tag("io.temp1"))

print("-- impossible value")
sensor(temp="150000")
check("150 °C: bad, out-of-range", wait_for(lambda: tag("io.temp1")["quality"] == "bad" and tag("io.temp1")["reason"] == "out-of-range"), tag("io.temp1"))
check("21.0 kept", abs(tag("io.temp1")["value"] - 21.0) < 1e-6, tag("io.temp1"))
sensor(temp="garbage")
time.sleep(1.5)
check("text instead of a number: not stored", abs(tag("io.temp1")["value"] - 21.0) < 1e-6 and tag("io.temp1")["quality"] == "bad", tag("io.temp1"))

sensor(temp="0", rh="0")
time.sleep(1.5)
check("all zeros (DHT11 after power-up): not stored", abs(tag("io.temp1")["value"] - 21.0) < 1e-6, tag("io.temp1"))
sensor(temp="21000", rh="50000")
check("good again", wait_for(lambda: tag("io.temp1")["quality"] == "good"), tag("io.temp1"))

print("-- device gone and back under another number")
shutil.rmtree(DEV)
other = os.path.join(IIO, "iio:device1")
sensor(dev=os.path.join(IIO, "iio:device0"), name="mcp3008", temp="1000", rh="1000")   # another IIO device
check("another IIO device is not taken for the sensor: bad, its value never stored",
      wait_for(lambda: tag("io.temp1")["quality"] == "bad") and abs(tag("io.temp1")["value"] - 21.0) < 1e-6, tag("io.temp1"))
sensor(dev=other, temp="19500", rh="55000")
check("found as iio:device1, good", wait_for(lambda: tag("io.temp1")["quality"] == "good" and abs(tag("io.temp1")["value"] - 19.5) < 1e-6), tag("io.temp1"))
check("age fresh", tag("io.temp1")["ageMs"] < 2000, tag("io.temp1"))

print("ALL CHECKS PASS" if not fails else f"{fails} FAILED")
sys.exit(1 if fails else 0)
