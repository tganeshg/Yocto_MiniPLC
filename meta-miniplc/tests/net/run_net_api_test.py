#!/usr/bin/env python3
"""Network settings on the Pi, end to end: REST, safe apply (undone after a minute
unless kept), the device name, Ethernet moved to a fixed address and back by itself,
the Wi-Fi hotspot on and off, a real Wi-Fi search. About 5 minutes.

Ethernet stays at the same address throughout (fixed = the address it has); the device
may be unreachable for a few seconds while Ethernet restarts. Everything is put back as
it was found. Do not press Keep on the web page meanwhile: the test waits for undos. A Wi-Fi network is not joined (that needs its password: do it on the page).
Env: PI_IP (default 10.42.0.252). --quick skips the Ethernet and hotspot parts."""
import json, os, secrets, subprocess, sys, time, urllib.error, urllib.request

PI = os.environ.get("PI_IP", "10.42.0.252")
SSH = ["ssh", "-o", "UserKnownHostsFile=/tmp/known_hosts_pi", "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes",
       "-o", "ConnectTimeout=5", f"root@{PI}"]
QUICK = "--quick" in sys.argv
bad = 0


def check(c, what, d=""):
    global bad
    print(("  ok   " if c else "  FAIL ") + what + ("" if c else f"  {str(d)[:500]}"))
    bad += not c
    return c


def ssh(cmd):
    return subprocess.run(SSH + [cmd], capture_output=True, text=True, timeout=60).stdout


def req(method, path, body=None, timeout=30):
    data = json.dumps(body).encode() if body is not None else None
    r = urllib.request.Request(f"http://{PI}/api{path}", data=data, method=method,
                               headers={"Content-Type": "application/json"} if data else {})
    try:
        with urllib.request.urlopen(r, timeout=timeout) as resp:
            return resp.status, json.loads(resp.read() or b"null")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"null")


def until(fn, secs, step=1.0):
    end = time.time() + secs
    while time.time() < end:
        try:
            v = fn()
            if v:
                return v
        except Exception:
            pass
        time.sleep(step)
    return None


def reachable():
    return req("GET", "/config/network", timeout=3)[0] == 200


st, start = req("GET", "/config/network")
check(st == 200 and start["pendingSeconds"] is None, "settings read, nothing waiting", start)
if start["pendingSeconds"] is not None:
    sys.exit("a change waits to be kept: keep or undo it first")
name0 = start["hostname"]
eth0 = ssh("ip -4 -o addr show eth0").split()
addr0 = next((w for w in eth0 if "/" in w and w[0].isdigit()), "")
check(addr0.startswith(PI + "/"), f"Ethernet at {addr0}")
plc0 = ssh("pidof plc-runtime").strip()
print("== checks")
st, e = req("POST", "/config/network", {"ethernet": {"mode": "static", "address": PI, "netmask": "255.255.255.0", "gateway": "10.9.9.9"}})
check(st == 400 and "not in the network" in e.get("error", ""), "a gateway outside the network: refused with a sentence", (st, e))
st, e = req("POST", "/config/network", {"hostname": "has space"})
check(st == 400 and req("GET", "/config/network")[1]["hostname"] == name0, "a wrong device name: refused, nothing changed", (st, e))

print("== device name, kept")
st, r = req("POST", "/config/network", {"hostname": "fx-net-test"})
check(st == 200 and 55 <= (r["pendingSeconds"] or 0) <= 60, "applied, a minute to keep it", r)
check(until(lambda: ssh("hostname").strip() == "fx-net-test", 15), "hostname is fx-net-test")
check("127.0.1.1 fx-net-test" in ssh("cat /etc/hosts"), "and in /etc/hosts")
st, r = req("POST", "/config/network/keep")
check(st == 200 and r["pendingSeconds"] is None, "kept")

print("== device name, undone")
st, r = req("POST", "/config/network", {"hostname": name0})
st, r = req("POST", "/config/network/undo")
check(st == 200 and r["hostname"] == "fx-net-test" and ssh("hostname").strip() == "fx-net-test", "undo: the kept name is back", r)
st, r = req("POST", "/config/network", {"hostname": name0})
check(req("POST", "/config/network/keep")[0] == 200 and until(lambda: ssh("hostname").strip() == name0, 15), f"back to {name0}")

print("== not kept: undone by itself after a minute")
st, r = req("POST", "/config/network", {"hostname": "fx-not-kept"})
check(until(lambda: ssh("hostname").strip() == "fx-not-kept", 15), "applied")
t0 = time.time()
check(until(lambda: ssh("hostname").strip() == name0, 80), "undone without anybody")
took = time.time() - t0
check(55 <= took + 2 <= 70 and req("GET", "/config/network")[1]["pendingSeconds"] is None, f"after about a minute ({took:.0f} s)")

if not QUICK:
    print("== Ethernet fixed at the same address, not kept")
    st, r = req("POST", "/config/network", {"ethernet": {"mode": "static", "address": PI, "netmask": "255.255.255.0", "gateway": "10.42.0.1", "dns": ["10.42.0.1"]}})
    check(st == 200 and r["ethernet"]["mode"] == "static", "saved", r)
    time.sleep(3)
    check(until(reachable, 40), "the device answers again")
    a = ssh("ip -4 -o addr show eth0")
    check(f"{PI}/24" in a and "dynamic" not in a and "forever" in a, "Ethernet fixed (not from DHCP)", a)
    check(not ssh("ps | grep '[d]hcpcd: eth0'").strip(), "no DHCP client on Ethernet")
    check("iface eth0 inet static" in ssh("cat /etc/network/interfaces") and "nameserver 10.42.0.1" in ssh("cat /etc/resolv.conf"), "interfaces and resolv.conf")

    def undone():
        st, g = req("GET", "/config/network", timeout=3)
        return st == 200 and g["pendingSeconds"] is None and g["ethernet"]["mode"] == "dhcp"
    check(until(undone, 100, 2), "not kept: the settings are automatic again by themselves")
    check(until(lambda: "dynamic" in ssh("ip -4 -o addr show eth0"), 40, 2), "and Ethernet gets its address from DHCP again")
    check("iface eth0 inet dhcp" in ssh("cat /etc/network/interfaces") and ssh("pidof dhcpcd").strip(), "interfaces automatic, DHCP client running")

    print("== hotspot on, then off")
    pw = secrets.token_urlsafe(12)
    st, r = req("POST", "/config/network", {"wifi": {"role": "hotspot", "hotspot": {"password": pw, "channel": 6}}})
    check(st == 200 and r["wifi"]["role"] == "hotspot" and r["wifi"]["hotspot"]["passwordSet"] and pw not in json.dumps(r), "saved; the password does not come back")
    s = until(lambda: (lambda x: x if x["wifi"]["state"] == "hotspot" else None)(req("GET", "/config/network/status")[1]), 40)
    check(s is not None and s["wifi"]["ssid"] == start["wifi"]["hotspot"]["ssid"], "status: hotspot on", s)
    info = ssh("iw dev wlan0 info; ip -4 -o addr show wlan0; pidof udhcpd")
    check("type AP" in info and "192.168.50.1/24" in info and info.strip().split("\n")[-1].strip().isdigit(), "the adapter is an access point at 192.168.50.1, handing out addresses", info)
    st, sc = req("GET", "/config/network/scan")
    check(st == 409 or "hotspot" in (sc.get("error") or ""), "no search while the hotspot is on", (st, sc))
    check(req("POST", "/config/network/keep")[0] == 200, "kept")
    st, r = req("POST", "/config/network", {"wifi": {"role": "off"}})
    check(req("POST", "/config/network/keep")[0] == 200, "off, kept")
    check(until(lambda: "state DOWN" in ssh("ip link show wlan0") and not ssh("pidof udhcpd wpa_supplicant").strip(), 20),
          "the adapter is off, nothing left running")
    if start["wifi"]["role"] != "off":                  # as found (the saved password stays)
        st, r = req("POST", "/config/network", {"wifi": {"role": start["wifi"]["role"]}})
        check(st == 200 and req("POST", "/config/network/keep")[0] == 200, f"Wi-Fi back to {start['wifi']['role']}, kept", r)
        if start["wifi"]["role"] == "client":
            check(until(lambda: req("GET", "/config/network/status")[1]["wifi"]["state"] == "connected", 60), "connected again")
    check(ssh("stat -c %a /etc/plc/network.json /etc/flexidon/net/wpa_supplicant-wlan0.conf").split() == ["600", "600"], "the files with passwords: root only")

print("== Wi-Fi search")
wifi_was = req("GET", "/config/network/status")[1]["wifi"]["state"]
st, sc = req("GET", "/config/network/scan", timeout=40)
check(st == 200 and len(sc.get("networks", [])) > 0, f"{len(sc.get('networks', []))} networks in reach", sc)
if wifi_was == "off":
    check(until(lambda: "state DOWN" in ssh("ip link show wlan0"), 10), "the adapter is off again afterwards")
else:
    check(until(lambda: req("GET", "/config/network/status")[1]["wifi"]["state"] == wifi_was, 20),
          f"the search ran next to the connection, still {wifi_was}")

print("== DNS order")
both = ssh("ls /run/dhcpcd/hook-state/resolv.conf/ 2>/dev/null").split()
if "eth0.dhcp" in both and "wlan0.dhcp" in both:
    ssh("dhcpcd -n wlan0 >/dev/null 2>&1")            # Wi-Fi's dhcpcd writes resolv.conf last
    time.sleep(3)
    first = next((l.split()[1] for l in ssh("cat /etc/resolv.conf").split("\n") if l.startswith("nameserver ")), "")
    eth = next((l.split()[1] for l in ssh("cat /run/dhcpcd/hook-state/resolv.conf/eth0.dhcp").split("\n") if l.startswith("nameserver ")), "?")
    check(first == eth, f"Ethernet's DNS server first ({eth}), even when Wi-Fi's DHCP wrote the file", ssh("cat /etc/resolv.conf"))
else:
    print("  skip (needs Ethernet and Wi-Fi both automatic and connected)")

print("== the rest")
st, s = req("GET", "/config/network/status")
check(st == 200 and s["wifi"]["present"] and s["pendingSeconds"] is None, "status", s)
check(ssh("pidof plc-runtime").strip() == plc0, "the PLC kept running")
end = req("GET", "/config/network")[1]
check(end["hostname"] == name0 and end["ethernet"]["mode"] == start["ethernet"]["mode"] and end["wifi"]["role"] == start["wifi"]["role"],
      "settings as found", end)
print(f"network on the Pi: {'ALL PASS' if not bad else f'{bad} FAILED'}")
sys.exit(1 if bad else 0)
