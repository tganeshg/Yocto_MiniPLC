#!/usr/bin/env python3
"""Step 0 of design 04: the C encoder's output read by the separate Python decoder,
and Python-built NCMD payloads read by the C reader.

  spb_check.py SPB_ENCODE_TEST_BINARY
"""
import math
import struct
import subprocess
import sys

import spb_decode as d

BIN = sys.argv[1]
passed = failed = 0


def check(cond, what, detail=""):
    global passed, failed
    if cond:
        passed += 1
    else:
        failed += 1
        print(f"  FAIL {what} {detail}")


p = d.decode(bytes.fromhex(subprocess.run([BIN, "dump"], capture_output=True, text=True, check=True).stdout.strip()))
m = {x.get("name", f"alias{x.get('alias')}"): x for x in p["metrics"]}
check(p["timestamp"] == 1796976687021 and p["seq"] == 42, "payload timestamp and seq (seq written last)", p)
check(len(p["metrics"]) == 15, "15 metrics", len(p["metrics"]))
check(m["bdSeq"]["datatype"] == 8 and m["bdSeq"]["value"] == 7, "bdSeq UInt64 7", m["bdSeq"])
check(m["Node Control/Rebirth"]["value"] is False and m["Node Control/Rebirth"]["datatype"] == 11, "rebirth false")
t = m["sys/cpu_temp"]
check(t["alias"] == 10 and t["timestamp"] == 1796976687000 and t["datatype"] == 9 and t["value"] == 47.25, "float with alias, timestamp", t)
check(t["properties"] == {"engUnit": {"type": 12, "value": "°C"}, "Quality": {"type": 3, "value": 192},
                          "Documentation": {"type": 12, "value": "CPU temperature"}}, "properties", t["properties"])
for name, want, dt in (("i8", -128, 1), ("i16", -32768, 2), ("i32", -2**31, 3), ("i64", -2**63, 4), ("u8", 255, 5),
                       ("u32", 2**32 - 1, 7), ("u64", 2**64 - 1, 8), ("dt", 1796976687021, 13)):
    check(m[name]["value"] == want and m[name]["datatype"] == dt, f"{name} = {want}", m[name])
check(m["i8"]["value_field"] == 10 and m["i64"]["value_field"] == 11 and m["u64"]["value_field"] == 11,
      "small ints in int_value, 64-bit in long_value")
check(m["dbl"]["value"] == -1.0e-300, "double", m["dbl"])
check(m["txt"]["value"] == "Zähler 1", "UTF-8 string", m["txt"])
check(m["never"].get("is_null") is True and "value" not in m["never"] and m["never"]["properties"]["Quality"]["value"] == 0,
      "null value with quality 0", m["never"])
h = m["alias10"]
check("name" not in h and h["is_historical"] and h["value"] == -0.5 and h["timestamp"] == 1, "historical by alias", h)


def ncmd(payload, alias=None):
    a = [BIN, "ncmd", payload.hex()] + ([str(alias)] if alias is not None else [])
    return subprocess.run(a, capture_output=True, text=True, check=True).stdout.strip()


check(ncmd(d.ncmd_rebirth()) == "rebirth=1 other=", "Python NCMD rebirth -> C: rebirth")
check(ncmd(d.ncmd_rebirth(value=False)) == "rebirth=0 other=", "rebirth false -> none")
check(ncmd(d.ncmd_rebirth(alias=5), alias=5) == "rebirth=1 other=", "rebirth by alias")
check(ncmd(d.ncmd([("Node Control/Reboot", None, 11, True)])) == "rebirth=0 other=Node Control/Reboot", "reboot: ignored")
check(ncmd(d.ncmd([("plc/count", None, 3, -1), ("Node Control/Rebirth", None, 11, True)], ts=5)) == "rebirth=1 other=plc/count",
      "write + rebirth in one: rebirth only, the write named")
check(ncmd(d.ncmd([("x", None, 12, "hello")])) == "rebirth=0 other=x", "string metric")
check(ncmd(bytes.fromhex("12ff01")) == "bad", "length past the end -> bad")
check(ncmd(b"\x0f") == "bad", "wire type 7 -> bad")
# random junk never crashes the reader
import random
rnd = random.Random(4)
crash = 0
for i in range(3000):
    b = bytes(rnd.randrange(256) for _ in range(rnd.randrange(1, 60)))
    r = subprocess.run([BIN, "ncmd", b.hex()], capture_output=True, text=True)
    crash += r.returncode != 0 or not (r.stdout.startswith("bad") or r.stdout.startswith("rebirth="))
check(crash == 0, "3000 random payloads: no crash", crash)

print(f"spb_check: {passed} passed, {failed} failed")
sys.exit(1 if failed else 0)
