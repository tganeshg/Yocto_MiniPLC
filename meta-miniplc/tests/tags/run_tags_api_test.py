#!/usr/bin/env python3
"""
Tag registry and REST test on the Pi (plc-firmware).

  GET  /api/tags, /api/tags/values       GET+POST /api/config/tags

Checks that tags appear from saved DLMS / Modbus settings, names, what a save
refuses, files changed by hand or damaged, user edits, and live values with
quality (a small helper, tag_poke, plays the driver). No meter or simulator is
needed: connections are saved disabled. The Pi's settings are restored at the end.

Needs: ssh to the Pi, and a cross compiler left by BitBake in some work directory.
Env: PI_IP (default 10.42.0.252). Pure stdlib.
"""
import copy
import glob
import json
import os
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

PI_IP = os.environ.get("PI_IP", "10.42.0.252")
BASE = f"http://{PI_IP}/api"
OPT = ["-o", "UserKnownHostsFile=/tmp/known_hosts_pi", "-o", "StrictHostKeyChecking=no",
       "-o", "BatchMode=yes"]
SSH = ["ssh", *OPT, f"root@{PI_IP}"]
FILES = ["dlms_master.json", "modbus_master.json", "tags.json"]
LAYER = Path(__file__).resolve().parents[2]

fails = 0


def check(name, ok, detail=""):
    global fails
    print(f"  {'PASS' if ok else 'FAIL'}  {name}" + (f"   [{detail}]" if detail != "" else ""), flush=True)
    fails += 0 if ok else 1
    return ok


def ssh(cmd, data=None):
    return subprocess.run(SSH + [cmd], capture_output=True, text=True, timeout=60, input=data).stdout


def http(method, path, body=None):
    data = body if isinstance(body, bytes) else json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method=method,
                                 headers={"Content-Type": "application/json"} if data else {})
    try:
        with urllib.request.urlopen(req, timeout=40) as r:
            txt = r.read().decode()
            return r.status, (json.loads(txt) if txt else None)
    except urllib.error.HTTPError as e:
        txt = e.read().decode()
        try:
            return e.code, json.loads(txt)
        except Exception:
            return e.code, txt


def tags():
    return {t["id"]: t for t in http("GET", "/tags")[1]["tags"]}


def value(tag_id):
    for t in http("GET", f"/tags/values?prefix={tag_id}")[1]["tags"]:
        if t["id"] == tag_id:
            return t
    return None


def wait_for(fn, sec=8):
    end = time.time() + sec
    while time.time() < end:
        if fn():
            return True
        time.sleep(0.3)
    return False


def poke(*a):
    return subprocess.run(SSH + ["/tmp/tag_poke " + " ".join(str(x) for x in a)],
                          capture_output=True, text=True, timeout=20).returncode


def dread(name, obis, addr, dt="uint32", **kw):
    return dict(dict(name=name, enabled=True, obis=obis, objectType="register", attribute=2,
                     dataType=dt, multiplier=1, unit="", poolAddress=addr), **kw)


def mread(name, addr, pool, dt="uint16", fn="holding", **kw):
    return dict(dict(name=name, enabled=True, unitId=1, fn=fn, address=addr, dataType=dt, quantity=1,
                     wordOrder="ABCD", multiplier=1, poolAddress=pool), **kw)


DLMS = {"connection": {"enabled": False, "ip": "10.42.0.1", "port": 4059, "clientAddress": 16,
                       "serverAddress": 1, "authentication": "none", "pollMs": 5000},
        "reads": [dread("E_IMP", "1.0.1.8.0.255", 6100, unit="kWh", multiplier=0.001),
                  dread("Voltage L1 (V)", "1.0.32.7.0.255", 6102, "uint16", multiplier=0.1, unit="V"),
                  dread("", "1.0.14.7.0.255", 6104, "uint16"),
                  dread("", "1.0.1.6.0.255", 6106, attribute=5),
                  dread("Unused", "1.0.2.8.0.255", 6108, enabled=False),
                  dread("Big", "1.0.3.8.0.255", 6110, "uint64")]}
MODBUS = {"connection": {"enabled": False, "transport": "tcp", "ip": "10.42.0.1", "port": 502, "pollMs": 1000},
          "reads": [mread("Temp", 0, 7000, "int32", multiplier=0.5),
                    mread("Coils", 0, 7010, "bool", "coil", quantity=12),
                    mread("", 5, 7030, "bool", bit=3),
                    mread("Serial", 10, 7040, "string", length=7),
                    mread("", 100, 7050, unitId=9),
                    mread("Temps", 20, 7060, "float32", quantity=3)]}


def mut(doc, fn):
    d = copy.deepcopy(doc)
    fn(d)
    return d


def refuse(path, name, doc, must_say):
    st, d = http("POST", path, doc)
    msg = d.get("error", "") if isinstance(d, dict) else str(d)
    check(f"refused: {name}", st == 400 and must_say in msg, f"{st} {msg}")


def build_poke(out):
    tail = "recipe-sysroot-native/usr/bin/arm-poky-linux-gnueabi/arm-poky-linux-gnueabi-gcc"
    cc = glob.glob(str(LAYER.parent / "build/tmp/work/arm1176*/*/*" / tail))
    if not cc:
        raise SystemExit("no cross compiler; run 'bitbake -c compile -f libmdcu-pool' first")
    cc = cc[0]
    w = cc[:-len(tail)]
    pool = LAYER / "recipes-miniplc/libmdcu-pool/files"
    subprocess.run([cc, f"--sysroot={w}recipe-sysroot", "-mcpu=arm1176jzf-s", "-mfpu=vfp", "-mfloat-abi=hard",
                    "-O2", "-std=gnu11", f"-I{pool}", "-o", out, str(LAYER / "tests/tags/tag_poke.c"),
                    str(pool / "mdcu_pool.c"), str(pool / "mdcu_tag.c"), "-lrt", "-lpthread", "-lm"], check=True)


def main():
    print(f"== tag registry and REST test against {BASE}")
    with tempfile.TemporaryDirectory() as tmp:
        build_poke(tmp + "/tag_poke")
        subprocess.run(["scp", "-q", *OPT, tmp + "/tag_poke", f"root@{PI_IP}:/tmp/tag_poke"], check=True)
    ssh("rm -rf /tmp/tags-backup; mkdir -p /tmp/tags-backup; cd /etc/plc && "
        + "; ".join(f"[ -f {f} ] && cp -p {f} /tmp/tags-backup/" for f in FILES)
        + "; rm -f " + " ".join(FILES))
    try:
        run()
    finally:
        ssh("cd /etc/plc; rm -f " + " ".join(FILES) + "; cp -p /tmp/tags-backup/* /etc/plc/ 2>/dev/null; "
            "rm -rf /tmp/tags-backup /tmp/tag_poke; "
            "/etc/init.d/dlms-poller restart </dev/null >/dev/null 2>&1; "
            "/etc/init.d/modbus-poller restart </dev/null >/dev/null 2>&1")
        print("\n(restored the Pi's settings)")
    print(f"\n{'ALL PASS' if fails == 0 else str(fails) + ' FAILED'}")
    return 0 if fails == 0 else 1


def run():
    print("\n-- nothing configured")
    check("no protocol tags, within seconds of removing the files",
          wait_for(lambda: {k for k in tags() if not k.startswith(("plc.", "io."))} ==
                   {"sys.cpu_temp", "sys.uptime", "sys.epoch", "sys.heartbeat"}))
    check("digital I/O and PLC status are tags", {"io.di1", "io.do4", "plc.state", "plc.missed"} <= set(tags()))
    check("GET /api/tags/nope is 404", http("GET", "/tags/nope")[0] == 404)
    check("POST /api/tags is 405", http("POST", "/tags", {})[0] == 405)
    check("DLMS default device name", http("GET", "/config/dlms/master")[1]["connection"]["deviceName"] == "meter1")
    check("Modbus default device name", http("GET", "/config/modbus/master")[1]["connection"]["deviceName"] == "modbus1")
    rm = http("GET", "/regmap")[1]["tags"]
    check("/api/regmap unchanged", [t["name"] for t in rm] == ["sys.cpu_temp", "sys.uptime", "sys.epoch", "sys.heartbeat"]
          and rm[0]["type"] == "i32" and rm[0]["reg"] == 0)

    print("\n-- tags from DLMS settings")
    g = http("GET", "/tags")[1]["generation"]
    st, d = http("POST", "/config/dlms/master", DLMS)
    check("saved", st == 204, f"{st} {d}")
    t = tags()
    want = {"meter1.e_imp", "meter1.voltage_l1_v", "meter1.1_0_14_7_0_255", "meter1.1_0_1_6_0_255_a5", "meter1.big"}
    check("one tag per enabled reading, names as designed", {k for k in t if k.startswith("meter1.")} == want,
          sorted(k for k in t if k.startswith("meter1.")))
    e = t.get("meter1.e_imp", {})
    check("type, scale, unit, address, source", (e.get("type"), e.get("scale"), e.get("unit"), e.get("address"),
          e.get("source"), e.get("label")) == ("u32", 0.001, "kWh", 6100, "dlms", "E_IMP"), e)
    check("stale limit is 3 polls", e.get("staleMs") == 15000)
    check("generation changed", http("GET", "/tags")[1]["generation"] != g)
    check("file mode still 0600, nothing left over",
          ssh("stat -c %a /etc/plc/dlms_master.json; ls /etc/plc | grep -v '^plc$'").split() == ["600", "dlms_master.json"])

    print("\n-- tags from Modbus settings")
    st, d = http("POST", "/config/modbus/master", MODBUS)
    check("saved", st == 204, f"{st} {d}")
    t = tags()
    want = {"modbus1.temp", "modbus1.coils", "modbus1.holding_5_b3", "modbus1.serial", "modbus1.u9_holding_100", "modbus1.temps"}
    check("names as designed", {k for k in t if k.startswith("modbus1.")} == want,
          sorted(k for k in t if k.startswith("modbus1.")))
    check("array, string and bool", t["modbus1.coils"]["count"] == 12 and t["modbus1.coils"]["type"] == "bool" and
          t["modbus1.serial"]["type"] == "string" and t["modbus1.serial"]["registers"] == 4 and
          t["modbus1.temps"]["registers"] == 6)
    check("DLMS tags still there", "meter1.e_imp" in t)

    print("\n-- what a save refuses")
    D, M = "/config/dlms/master", "/config/modbus/master"
    before = ssh("md5sum /etc/plc/*.json")
    for dev in ["Meter 1", "sys", "1a", "", "a" * 21, "a.b", 5]:
        refuse(D, f"device name {dev!r}", mut(DLMS, lambda d: d["connection"].update(deviceName=dev)), "deviceName")
    refuse(D, "device name of the other protocol", mut(DLMS, lambda d: d["connection"].update(deviceName="modbus1")), "already used")
    refuse(D, "same name twice", mut(DLMS, lambda d: d["reads"].append(dread("e-imp", "1.0.9.8.0.255", 6200))), "different names")
    refuse(D, "unnamed reading twice", mut(DLMS, lambda d: d["reads"].append(dread("", "1.0.14.7.0.255", 6200))), "different names")
    refuse(D, "multiplier 0", mut(DLMS, lambda d: d["reads"][0].update(multiplier=0)), "multiplier")
    refuse(D, "address used by Modbus", mut(DLMS, lambda d: d["reads"][0].update(poolAddress=6999)), "Modbus")
    refuse(M, "same name twice", mut(MODBUS, lambda d: d["reads"].append(mread("TEMP", 1, 7200))), "different names")
    refuse(M, "address used by DLMS (inside an array)", mut(MODBUS, lambda d: d["reads"][1].update(poolAddress=6090)), "DLMS")
    refuse(M, "multiplier 0", mut(MODBUS, lambda d: d["reads"][0].update(multiplier=0)), "multiplier")
    check("refused saves changed no file", ssh("md5sum /etc/plc/*.json") == before)
    st, _ = http("POST", D, mut(DLMS, lambda d: d["reads"].append(dread("Off", "1.0.9.8.0.255", 7000, enabled=False))))
    check("a disabled reading may share an address", st == 204, st)
    st, _ = http("POST", D, mut(DLMS, lambda d: d["reads"].append(dread("Same", "1.0.9.8.0.255", 6100))))
    check("sharing inside one protocol is still allowed", st == 204, st)

    print("\n-- device name")
    st, _ = http("POST", D, mut(DLMS, lambda d: d["connection"].update(deviceName="main_meter")))
    check("renamed: tags follow", st == 204 and "main_meter.e_imp" in tags() and "meter1.e_imp" not in tags(), st)
    st, _ = http("POST", D, DLMS)
    check("a page that does not send it keeps it", st == 204 and "main_meter.e_imp" in tags())
    st, _ = http("POST", D, mut(DLMS, lambda d: d["connection"].update(deviceName="meter1")))
    check("renamed back", st == 204 and "meter1.e_imp" in tags())

    print("\n-- live values")
    v = value("meter1.e_imp")
    check("never read: waiting, no value, no time", v and v["quality"] == "waiting" and v["value"] is None and
          v["raw"] is None and v["time"] is None and v["code"] == 0, v)
    check("driver writes", poke("write", "meter1.e_imp", 1234567 & 0xFFFF, 1234567 >> 16) == 0)
    v = value("meter1.e_imp")
    check("good, raw and scaled", v["quality"] == "good" and v["code"] == 192 and v["raw"] == 1234567 and
          v["value"] == 1234.567, v)
    check("age and time fit together", v["ageMs"] < 5000 and abs(http("GET", "/tags/values")[1]["time"] - v["time"]) < 10000)
    poke("fail", "meter1.e_imp", 2)
    v = value("meter1.e_imp")
    check("failed read: bad, reason, last value kept", v["quality"] == "bad" and v["reason"] == "rejected" and
          v["value"] == 1234.567 and v["errors"] == 1, v)
    poke("write", "meter1.big", 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF)
    check("64-bit raw is exact text", value("meter1.big")["raw"] == "18446744073709551615", value("meter1.big")["raw"])
    poke("write", "modbus1.temp", 0xFFFE, 0xFFFF)
    check("negative, scaled", value("modbus1.temp")["raw"] == -2 and value("modbus1.temp")["value"] == -1)
    poke("write", "modbus1.coils", *[0, 1] * 6)
    check("bool array", value("modbus1.coils")["value"] == [False, True] * 6, value("modbus1.coils")["value"])
    poke("write", "modbus1.temps", 0, 0x3FC0, 0, 0xC000, 0, 0x7FC0)     # 1.5, -2.0, NaN
    v = value("modbus1.temps")
    check("float array, not-a-number is null", v["value"] == [1.5, -2, None], v["value"])
    poke("write", "modbus1.serial", 0x4241, 0x0143, 0x80, 0)
    check("odd bytes in a string stay valid JSON", value("modbus1.serial")["value"] == "ABC??", value("modbus1.serial")["value"])
    only = [x["id"] for x in http("GET", "/tags/values?prefix=modbus1.")[1]["tags"]]
    check("prefix filter", only and all(x.startswith("modbus1.") for x in only) and len(only) == 6, len(only))
    check("over-long prefix refused", http("GET", "/tags/values?prefix=" + "a" * 70)[0] == 400)

    print("\n-- user edits")
    E = "/config/tags"
    poke("write", "meter1.voltage_l1_v", 2301)
    st, d = http("POST", E, {"tags": {"meter1.voltage_l1_v": {"label": "Grid voltage", "unit": "°V", "scale": 0.2,
                 "offset": -1, "staleMs": 1000, "description": "Phase 1, main board"}}})
    check("saved", st == 204, f"{st} {d}")
    t = tags()["meter1.voltage_l1_v"]
    check("shown", (t["label"], t["unit"], t["scale"], t["offset"], t["staleMs"], t["description"]) ==
          ("Grid voltage", "°V", 0.2, -1, 1000, "Phase 1, main board") and
          set(t["edited"]) == {"label", "unit", "scale", "offset", "staleMs", "description"}, t)
    v = value("meter1.voltage_l1_v")
    check("value kept and rescaled", v["raw"] == 2301 and abs(v["value"] - 459.2) < 1e-6, v)
    time.sleep(1.3)
    check("edited stale limit works", value("meter1.voltage_l1_v")["quality"] == "stale" and
          value("meter1.voltage_l1_v")["code"] == 500)
    bad = {"scale 0": {"scale": 0}, "scale text": {"scale": "2"}, "staleMs 5": {"staleMs": 5}, "staleMs 1.5": {"staleMs": 1000.5},
           "label 40": {"label": "x" * 40}, "unit control char": {"unit": "a\n"}, "label NUL": {"label": "a\u0000b"},
           "unknown field": {"id": "x"}, "label number": {"label": 5}, "huge offset": {"offset": 1e300},
           "not an object": 7}
    md5 = ssh("md5sum /etc/plc/tags.json")
    for k, p in bad.items():
        st, d = http("POST", E, {"tags": {"meter1.voltage_l1_v": p}})
        check(f"refused: {k}", st == 400 and d.get("error"), f"{st} {d}")
    st, d = http("POST", E, {"tags": {"meter1.big": {"label": "ok"}, "no.such": {"label": "x"}}})
    check("one bad tag: nothing is saved", st == 400 and tags()["meter1.big"]["label"] == "Big", f"{st} {d}")
    st, d = http("POST", E, {"tags": {"modbus1.serial": {"scale": 2}}})
    check("refused: scale on a string", st == 400, d)
    check("refused: no tags object", http("POST", E, {"x": 1})[0] == 400)
    check("refused: not JSON", http("POST", E, b"{nope")[0] == 400)
    check("refused edits changed nothing", ssh("md5sum /etc/plc/tags.json") == md5)

    http("POST", E, {"tags": {"meter1.voltage_l1_v": {"scale": None}}})
    t = tags()["meter1.voltage_l1_v"]
    check("one field reset", t["scale"] == 0.1 and t["label"] == "Grid voltage" and "scale" not in t["edited"], t)

    http("POST", D, mut(DLMS, lambda d: d["reads"].pop(1)))
    gone = "meter1.voltage_l1_v" not in tags()
    http("POST", D, DLMS)
    check("edit survives the reading being removed and added again",
          gone and tags()["meter1.voltage_l1_v"]["label"] == "Grid voltage")

    print("\n-- firmware restart")
    poke("write", "meter1.e_imp", 5, 0)
    ssh("/etc/init.d/plc-firmware restart </dev/null >/dev/null 2>&1")
    check("back up", wait_for(lambda: http("GET", "/tags")[0] == 200, 20))
    v = value("meter1.e_imp")
    check("values and quality kept", v and v["quality"] == "good" and v["raw"] == 5, v)
    check("edits kept", tags()["meter1.voltage_l1_v"]["label"] == "Grid voltage")
    http("POST", E, {"tags": {"meter1.voltage_l1_v": None}})
    t = tags()["meter1.voltage_l1_v"]
    check("whole tag reset", t["label"] == "Voltage L1 (V)" and t["edited"] == [] and t["staleMs"] == 15000, t)

    print("\n-- files changed by hand")
    doc = mut(DLMS, lambda d: d["reads"].extend([dread("E_IMP", "1.0.9.8.0.255", 6300), dread("E_IMP", "1.0.9.9.0.255", 6302),
                                                 dread("Zero", "1.0.9.7.0.255", 6304, multiplier=0)]))
    ssh("cat > /etc/plc/dlms_master.json", json.dumps(doc))
    check("picked up within seconds, repeated names numbered",
          wait_for(lambda: {"meter1.e_imp", "meter1.e_imp_2", "meter1.e_imp_3"} <= set(tags())))
    check("multiplier 0 treated as 1", tags().get("meter1.zero", {}).get("scale") == 1)
    doc["reads"].append(dread("Bad", "1.0.9.6.0.255", 49999))
    ssh("cat > /etc/plc/dlms_master.json", json.dumps(doc))
    time.sleep(4)
    check("an impossible tag is left out, the rest stay", "meter1.bad" not in tags() and "meter1.e_imp" in tags()
          and "modbus1.temp" in tags())
    ssh("echo '{broken' > /etc/plc/dlms_master.json")
    check("damaged DLMS file: Modbus and system tags stay",
          wait_for(lambda: not any(k.startswith("meter1.") for k in tags())) and
          {"modbus1.temp", "sys.uptime"} <= set(tags()))
    ssh("echo '[1,2' > /etc/plc/tags.json")
    time.sleep(3)
    check("damaged edits file: tags stay", "modbus1.temp" in tags())
    st, _ = http("POST", D, DLMS)
    check("saving again repairs it", st == 204 and "meter1.e_imp" in tags(), st)


if __name__ == "__main__":
    sys.exit(main())
