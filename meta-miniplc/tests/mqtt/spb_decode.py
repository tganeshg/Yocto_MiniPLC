#!/usr/bin/env python3
"""Sparkplug B payload decoder for the tests (design 04), standard library only.

Written from the Sparkplug 3.0 sparkplug_b.proto field list, separately from the
C encoder (spb_encode.c), so a mistake in one shows up against the other.

  decode(b)                   -> {"timestamp", "seq", "metrics": [ {...} ]}
  ncmd_rebirth(alias=None)    -> bytes of an NCMD payload asking for a rebirth
  python3 spb_decode.py HEX   prints the decoded payload
"""
import json
import struct
import sys

TYPES = {1: "Int8", 2: "Int16", 3: "Int32", 4: "Int64", 5: "UInt8", 6: "UInt16", 7: "UInt32", 8: "UInt64",
         9: "Float", 10: "Double", 11: "Boolean", 12: "String", 13: "DateTime", 14: "Text"}
SIGNED_SMALL = {1: 8, 2: 16, 3: 32}


class Bad(ValueError):
    pass


def _varint(b, i):
    v = s = 0
    while True:
        if i >= len(b):
            raise Bad("varint runs past the end")
        x = b[i]
        i += 1
        v |= (x & 0x7F) << s
        if not x & 0x80:
            return v, i
        s += 7
        if s > 63:
            raise Bad("varint too long")


def _fields(b):
    """(field, wire, value) for every field; value: int, bytes (len), or raw bytes (fixed)."""
    i = 0
    while i < len(b):
        key, i = _varint(b, i)
        f, w = key >> 3, key & 7
        if f == 0:
            raise Bad("field 0")
        if w == 0:
            v, i = _varint(b, i)
        elif w == 1:
            v, i = b[i:i + 8], i + 8
        elif w == 5:
            v, i = b[i:i + 4], i + 4
        elif w == 2:
            n, i = _varint(b, i)
            v, i = b[i:i + n], i + n
        else:
            raise Bad(f"wire type {w}")
        if i > len(b):
            raise Bad("field runs past the end")
        yield f, w, v


def _property_value(b):
    out = {}
    for f, w, v in _fields(b):
        if f == 1:
            out["type"] = v
        elif f == 2:
            out["is_null"] = bool(v)
        elif f == 3:
            out["value"] = v - (1 << 32) if out.get("type") in SIGNED_SMALL and v >= 1 << 31 else v
        elif f == 4:
            out["value"] = v
        elif f == 5:
            out["value"] = struct.unpack("<f", v)[0]
        elif f == 6:
            out["value"] = struct.unpack("<d", v)[0]
        elif f == 7:
            out["value"] = bool(v)
        elif f == 8:
            out["value"] = v.decode()
    return out


def _property_set(b):
    keys, vals = [], []
    for f, w, v in _fields(b):
        if f == 1:
            keys.append(v.decode())
        elif f == 2:
            vals.append(_property_value(v))
    if len(keys) != len(vals):
        raise Bad(f"{len(keys)} property keys but {len(vals)} values")
    return {k: v for k, v in zip(keys, vals)}


def _metric(b):
    m = {}
    raw = None
    for f, w, v in _fields(b):
        if f == 1:
            m["name"] = v.decode()
        elif f == 2:
            m["alias"] = v
        elif f == 3:
            m["timestamp"] = v
        elif f == 4:
            m["datatype"] = v
        elif f == 5:
            m["is_historical"] = bool(v)
        elif f == 6:
            m["is_transient"] = bool(v)
        elif f == 7:
            m["is_null"] = bool(v)
        elif f == 9:
            m["properties"] = _property_set(v)
        elif 10 <= f <= 16:
            if raw is not None:
                raise Bad("two values in one metric")
            raw = (f, v)
    if raw:
        f, v = raw
        dt = m.get("datatype")
        if f == 10:
            bits = SIGNED_SMALL.get(dt)
            m["value"] = v - (1 << 32) if bits and v >= 1 << 31 else v
            if bits and not -(1 << (bits - 1)) <= m["value"] < 1 << (bits - 1):
                raise Bad(f"{m['value']} does not fit {TYPES[dt]}")
        elif f == 11:
            m["value"] = v - (1 << 64) if dt == 4 and v >= 1 << 63 else v
        elif f == 12:
            m["value"] = struct.unpack("<f", v)[0]
        elif f == 13:
            m["value"] = struct.unpack("<d", v)[0]
        elif f == 14:
            m["value"] = bool(v)
        elif f == 15:
            m["value"] = v.decode()
        elif f == 16:
            m["value"] = bytes(v)
        m["value_field"] = f
    return m


def decode(b):
    out = {"metrics": []}
    for f, w, v in _fields(bytes(b)):
        if f == 1:
            out["timestamp"] = v
        elif f == 2:
            out["metrics"].append(_metric(v))
        elif f == 3:
            out["seq"] = v
        elif f == 4:
            out["uuid"] = v.decode()
        elif f == 5:
            out["body"] = bytes(v)
    return out


# ---- encoding, only what a host sends (NCMD) -----------------------------------------
def _ev(v):
    out = bytearray()
    while True:
        x = v & 0x7F
        v >>= 7
        out.append(x | (0x80 if v else 0))
        if not v:
            return bytes(out)


def _key(f, w):
    return _ev(f << 3 | w)


def _len(f, b):
    return _key(f, 2) + _ev(len(b)) + b


def ncmd(metrics, ts=None):
    """metrics: [(name or None, alias or None, datatype, value)] with bool / int / str values."""
    body = b""
    if ts is not None:
        body += _key(1, 0) + _ev(ts)
    for name, alias, dt, value in metrics:
        m = b""
        if name is not None:
            m += _len(1, name.encode())
        if alias is not None:
            m += _key(2, 0) + _ev(alias)
        m += _key(4, 0) + _ev(dt)
        if dt == 11:
            m += _key(14, 0) + _ev(1 if value else 0)
        elif dt == 12:
            m += _len(15, value.encode())
        else:
            m += _key(10, 0) + _ev(value & 0xFFFFFFFF)
        body += _len(2, m)
    return body


def ncmd_rebirth(alias=None, value=True):
    return ncmd([(None if alias is not None else "Node Control/Rebirth", alias, 11, value)])


if __name__ == "__main__":
    print(json.dumps(decode(bytes.fromhex(sys.argv[1])), indent=1, default=str))
