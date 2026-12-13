#!/usr/bin/env python3
"""REST of the network settings against a firmware whose flexidon-net runs dry (PC sandbox).
   net_api_check.py URL ROOT   (ROOT: the device's root as seen from here)"""
import json, os, stat, sys, time, urllib.error, urllib.request

URL, ROOT = sys.argv[1], sys.argv[2]
bad = 0


def check(c, what, d=""):
    global bad
    print(("  ok   " if c else "  FAIL ") + what + ("" if c else f"  {str(d)[:600]}"))
    bad += not c


def req(method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    r = urllib.request.Request(URL + "/api" + path, data=data, method=method, headers={"Content-Type": "application/json"} if data else {})
    try:
        with urllib.request.urlopen(r, timeout=15) as resp:
            return resp.status, json.loads(resp.read() or b"null")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"null")


for _ in range(240):
    try:
        st, g = req("GET", "/config/network")
        break
    except OSError:
        time.sleep(0.5)
else:
    sys.exit("  FAIL the firmware did not answer")

conf = os.path.join(ROOT, "etc/plc/network.json")
check(st == 200 and g["hostname"] == "flexidon" and g["ethernet"]["mode"] == "dhcp" and g["wifi"]["role"] == "off" and g["wifi"]["hotspot"]["ssid"] == "FlexiDon-1ACF"
      and g["pendingSeconds"] is None and g["confirmSeconds"] == 60, "defaults", g)
st, e = req("POST", "/config/network", {"ethernet": {"mode": "static", "address": "10.0.0.5", "netmask": "255.255.255.0", "gateway": "10.1.0.1"}})
check(st == 400 and "not in the network" in e["error"] and not os.path.exists(conf), "a wrong gateway: 400 with a sentence, nothing saved", (st, e))
st, e = req("POST", "/config/network", {"wifi": {"role": "client", "client": {"ssid": "Plant-WiFi"}}})
check(st == 400 and "password" in e["error"], "a network without its password: 400", (st, e))

st, r = req("POST", "/config/network", {"wifi": {"role": "client", "client": {"ssid": "Plant-WiFi", "security": "wpa2", "password": "s3cret-Plant!"}}})
check(st == 200 and r["wifi"]["role"] == "client" and r["wifi"]["client"]["passwordSet"] and 55 <= r["pendingSeconds"] <= 60, "Wi-Fi network saved, waits to be kept", r)
check("s3cret" not in json.dumps(r) and "password" not in r["wifi"]["client"], "the password does not come back")
check(json.load(open(conf))["wifi"]["client"]["password"] == "s3cret-Plant!" and stat.S_IMODE(os.stat(conf).st_mode) == 0o600, "saved, readable by root only")
time.sleep(2)
log = open(os.path.join(ROOT, "run/flexidon-net.log")).read()
check("/usr/sbin/flexidon-net-if restart wlan0" in log, "applied by flexidon-net", log)
wpa = open(os.path.join(ROOT, "etc/flexidon/net/wpa_supplicant-wlan0.conf")).read()
check('psk="s3cret-Plant!"' in wpa and "ssid=506c616e742d57694669" in wpa, "wpa_supplicant file written")
st, g = req("GET", "/config/network")
check("s3cret" not in json.dumps(g) and g["pendingSeconds"] is not None, "GET: no password, still waiting")

st, r = req("POST", "/config/network/keep")
check(st == 200 and r["pendingSeconds"] is None and not os.path.exists(os.path.join(ROOT, "etc/plc/network.prev.json")), "kept", r)

st, r = req("POST", "/config/network", {"hostname": "line-3", "wifi": {"client": {"ssid": "Plant-WiFi", "password": ""}}})
check(st == 200 and r["hostname"] == "line-3" and json.load(open(conf))["wifi"]["client"]["password"] == "s3cret-Plant!", "an empty password keeps the saved one", r)
st, r = req("POST", "/config/network/undo")
check(st == 200 and r["hostname"] == "flexidon" and r["pendingSeconds"] is None, "undo: the name is back", r)

st, s = req("GET", "/config/network/scan")
check(st == 200 and [n["ssid"] for n in s["networks"]] == ["Plant-WiFi", "New-WPA3", "Office Guest"], "scan", s)
st, s = req("GET", "/config/network/status")
check(st == 200 and s["wifi"]["state"] == "connected" and s["wifi"]["ssid"] == "Plant-WiFi", "status", s)
st, n = req("GET", "/system/network")
check(st == 200, "/api/system/network still answers", n)
st, e = req("GET", "/config/network/keep")
check(st == 405, "keep is POST only", st)
print(f"network rest: {'ALL PASS' if not bad else 'FAILED'}")
sys.exit(1 if bad else 0)
