#!/usr/bin/env python3
"""REST of Screens (design 05 step 2) against the real firmware in the PC sandbox.
   rest_check.py URL ETC_PLC   (ETC_PLC: the device's /etc/plc as seen from here)"""
import json, os, stat, struct, sys, time, urllib.error, urllib.request

URL, ETC = sys.argv[1], sys.argv[2]
bad = 0


def check(c, what, d=""):
    global bad
    print(("  ok   " if c else "  FAIL ") + what + ("" if c else f"  {str(d)[:600]}"))
    bad += not c


def req(method, path, body=None, raw=None):
    data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
    h = {"Content-Type": "application/octet-stream" if raw is not None else "application/json"} if data is not None else {}
    r = urllib.request.Request(URL + "/api" + path, data=data, method=method, headers=h)
    try:
        with urllib.request.urlopen(r, timeout=15) as resp:
            b = resp.read()
            return resp.status, (b if resp.headers.get("Content-Type") == "application/octet-stream" else json.loads(b or b"null"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"null")


def picture(w, h, fmt=1, extra=0):
    """A picture file as the web page makes it: header, RGB565 plane, alpha plane."""
    px = b"".join(struct.pack("<H", ((x * 31 // max(w - 1, 1)) << 11) | ((y * 63 // max(h - 1, 1)) << 5)) for y in range(h) for x in range(w))
    return b"FXP1" + struct.pack("<HHII", w, h, fmt, 0) + px + bytes([255]) * (w * h) + bytes(extra)


def obj(t, **kw):
    o = {"type": t, "x": 10, "y": 10, "w": 120, "h": 40}
    o.update(kw)
    return o


def pages(*objs, name="P1"):
    return {"version": 1, "pages": [{"name": name, "objects": list(objs)}]}


for _ in range(240):
    try:
        st, g = req("GET", "/screens")
        break
    except OSError:
        time.sleep(0.5)
else:
    sys.exit("  FAIL the firmware did not answer")

conf = os.path.join(ETC, "screens.json")
L = g.get("limits", {})
check(st == 200 and g["pages"] == [] and g["saved"] is False and "fileError" not in g, "nothing saved: no pages", g)
check(L.get("pages") == 128 and L.get("objects") == 64 and L.get("canvasWidth") == 716 and L.get("canvasHeight") == 400
      and L.get("textSizes") == [14, 16, 24, 32, 48] and L.get("writePrefix") == "plc.", "limits for the web editor", L)

# --- pages -------------------------------------------------------------------------
st, e = req("POST", "/screens", pages(obj("bar", tag="modbus1.level", min=5, max=1)))
check(st == 400 and e["error"] == "pages[0].objects[0].max: must be more than min" and not os.path.exists(conf), "a wrong page: 400 naming the object, nothing saved", (st, e))
st, e = req("POST", "/screens", pages(obj("button", tag="io.do1", label="B", action="toggle")))
check(st == 400 and "may only change PLC variables" in e["error"], "a button on io.do1: refused", (st, e))
st, e = req("POST", "/screens", pages(obj("picture", picture="logo")))
check(st == 400 and e["error"] == "pages[0].objects[0].picture: 'logo' is not on the device; upload it first", "a picture not uploaded: refused", (st, e))
st, e = req("POST", "/screens", raw=b"{not json")
check(st == 400, "not JSON: 400", (st, e))

# Types of the applied program's variables (tests/screens/run_host_test.sh writes them)
st, e = req("POST", "/screens", pages(obj("button", tag="plc.setpoint", label="B", action="toggle")))
check(st == 400 and "toggle needs a BOOL variable; 'plc.setpoint' is f32" in e["error"], "toggle on a REAL: refused", (st, e))
st, e = req("POST", "/screens", pages(obj("input", tag="plc.run_p2", min=0, max=1)))
check(st == 400 and "'plc.run_p2' is BOOL; use a button" in e["error"], "input on a BOOL: refused", (st, e))
st, e = req("POST", "/screens", pages(obj("input", tag="plc.count", min=-1, max=10)))
check(st == 400 and "min and max must lie within 0 to 65535" in e["error"], "input below an unsigned type: refused", (st, e))
st, e = req("POST", "/screens", pages(obj("button", tag="plc.count", label="B", action="set", value=2.5)))
check(st == 400 and "value 2.5 does not fit 'plc.count'" in e["error"], "a fraction for a whole number: refused", (st, e))
st, e = req("POST", "/screens", pages(obj("button", tag="plc.run_p2", label="B", action="set", value=2)))
check(st == 400 and "does not fit" in e["error"], "2 for a BOOL: refused", (st, e))

good = {"version": 1, "pages": [
    {"name": "Pump station 1", "objects": [
        obj("text", text="Pump station 1", size=24),
        obj("number", tag="modbus1.level", label="Tank level", decimals=2),
        obj("button", tag="plc.run_p2", label="Start pump 2", action="toggle"),
        obj("button", tag="plc.count", label="Reset", action="set", value=0),
        obj("input", tag="plc.setpoint", label="Set point", min=0, max=5.5, decimals=1),
        obj("input", tag="plc.not_there_yet", label="Later", min=0, max=1)]},
    {"name": "Leer \u00b0C"}]}
st, r = req("POST", "/screens", good)
check(st == 200 and len(r["pages"]) == 2 and r["pages"][0]["objects"][4]["max"] == 5.5, "a good file: saved", (st, r))
check(os.path.exists(conf) and stat.S_IMODE(os.stat(conf).st_mode) == 0o644, "screens.json mode 0644")
check(not os.path.exists(conf + ".new"), "no .new left")
st, g = req("GET", "/screens")
check(st == 200 and g["saved"] and g["pages"][1]["name"] == "Leer \u00b0C" and g["pages"][0]["objects"][0]["size"] == 24, "GET gives it back", g)

# a hand-edited file the HMI would refuse: GET says why, the old pages are not shown as good
with open(conf, "w") as f:
    f.write('{"pages":[{"name":"A","objects":[{"type":"bar"}]}]}')
st, g = req("GET", "/screens")
check(st == 200 and g["pages"] == [] and "pages[0].objects[0].x: is required" in g.get("fileError", ""), "a broken file: fileError", g)
st, r = req("POST", "/screens", good)
check(st == 200, "saved again")

# --- pictures -----------------------------------------------------------------------
pic = picture(40, 20)
st, r = req("POST", "/screens/pictures/logo", raw=pic)
check(st == 200 and r == {"name": "logo", "width": 40, "height": 20, "bytes": len(pic)}, "a picture: stored", (st, r))
pf = os.path.join(ETC, "screens", "logo.bin")
check(os.path.exists(pf) and stat.S_IMODE(os.stat(pf).st_mode) == 0o644, "logo.bin mode 0644")
st, b = req("GET", "/screens/pictures/logo")
check(st == 200 and b == pic, "read back the same bytes")
st, r = req("GET", "/screens/pictures")
check(st == 200 and r["pictures"] == [{"name": "logo", "width": 40, "height": 20, "bytes": len(pic)}] and r["usedBytes"] == len(pic)
      and r["maxBytes"] == 1048576 and r["maxTotal"] == 8388608, "list", r)
for name, data, want in [("x", b"PNG...", "not a picture made by the web page"), ("x", picture(4, 4, fmt=2), "unknown format 2"),
                         ("x", picture(4, 4, extra=1), "65 bytes, 4x4 needs 64"), ("x", picture(717, 1), "717x1: must be"),
                         ("Logo", pic, "picture name"), ("a.b", pic, "picture name")]:
    st, e = req("POST", "/screens/pictures/" + name, raw=data)
    check(st == 400 and want in e.get("error", ""), f"refused: {want}", (st, e))
st, e = req("GET", "/screens/pictures/nothing")
check(st == 404, "a missing picture: 404", (st, e))

# 8 MB in all: nine of 859 kB fit (with logo), the tenth does not
big = picture(716, 400)
n_ok = 0
for i in range(10):
    st, e = req("POST", f"/screens/pictures/big{i}", raw=big)
    if st == 200:
        n_ok += 1
    else:
        break
check(n_ok == 9 and st == 400 and "all pictures together may use 8 MB" in e["error"], f"8 MB in all: {n_ok} large pictures fit", (st, e))
st, r = req("POST", "/screens/pictures/big0", raw=big)
check(st == 200, "replacing one does not count it twice", (st, r))
for i in range(n_ok):
    req("DELETE", f"/screens/pictures/big{i}")

with_pic = json.loads(json.dumps(good))
with_pic["pages"][1]["objects"] = [obj("picture", picture="logo", w=40, h=20)]
st, r = req("POST", "/screens", with_pic)
check(st == 200, "a page with the uploaded picture: saved", (st, r))
st, e = req("DELETE", "/screens/pictures/logo")
check(st == 409 and e["error"] == "page 'Leer \u00b0C' uses this picture; remove it there first" and os.path.exists(pf), "a picture in use is not deleted", (st, e))
st, r = req("POST", "/screens", good)
st, e = req("DELETE", "/screens/pictures/logo")
check(st == 204 and not os.path.exists(pf), "deleted once no page uses it", (st, e))
st, e = req("DELETE", "/screens/pictures/logo")
check(st == 404, "deleted twice: 404", (st, e))

print(("ALL PASS" if not bad else f"{bad} FAILED"))
sys.exit(1 if bad else 0)
