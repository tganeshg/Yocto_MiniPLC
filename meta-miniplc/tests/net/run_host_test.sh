#!/usr/bin/env bash
# Network settings on the PC, no Pi: flexidon_net under sanitizers, the flexidon-net
# command in a dry run (it logs the commands it would run), then the REST calls from the
# real firmware in the sandbox of tests/mqtt/host/stack.sh. The PC's network is never touched.
# Needs gcc, cmake, bwrap and one image build (as tests/about/run_host_test.sh). KEEP=1 keeps the work folder.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
R="$HERE/../../recipes-miniplc"
N="$R/net-common"
W="$(mktemp -d)"
CACHE="${PLC_TEST_CACHE:-/tmp/plc-test-jsonc}"
cleanup() { kill %1 2>/dev/null || true; wait 2>/dev/null || true; [ -n "${KEEP:-}" ] && echo "kept $W" || rm -rf "$W"; }
trap cleanup EXIT
if [ ! -f "$CACHE/lib/libjson-c.a" ]; then
    (cd "$W" && tar xzf "$(ls "$HERE"/../../../build/downloads/json-c-*.tar.gz | head -1)" &&
     cmake -S json-c-* -B jb -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_SHARED_LIBS=OFF -DDISABLE_WERROR=ON \
         -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$CACHE" -DCMAKE_C_FLAGS=-std=gnu11 >/dev/null 2>&1 &&
     cmake --build jb -j4 >/dev/null 2>&1 && cmake --install jb >/dev/null 2>&1)
fi
F=(-std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I"$N" -I"$CACHE/include")

echo "== flexidon_net"
mkdir -p "$W/root/etc/mdcu" "$W/root/proc"
gcc "${F[@]}" -o "$W/net_test" "$HERE/net_test.c" "$N/flexidon_net.c" "$CACHE/lib/libjson-c.a"
"$W/net_test" "$W/root"

echo "== flexidon-net (dry run)"
gcc "${F[@]}" -o "$W/flexidon-net" "$N/flexidon_net_cli.c" "$N/flexidon_net.c" "$CACHE/lib/libjson-c.a"
sh -n "$N/flexidon-net-if" && sh -n "$N/flexidon-network.init"
C="$W/c"
mkdir -p "$C/etc/plc" "$C/run" "$C/proc" "$C/sys/class/net/wlan0" "$C/sys/class/net/can0"
echo raspberrypi > "$C/etc/hostname"
printf 'Serial\t\t: 0000000012801acf\n' > "$C/proc/cpuinfo"
echo 0x1002 > "$C/sys/class/net/wlan0/flags"; echo down > "$C/sys/class/net/can0/operstate"
export FLEXIDON_ROOT="$C" FLEXIDON_NET_DRYRUN=1 FLEXIDON_NET_IW="$HERE/fake_iw.sh"
python3 - "$W/flexidon-net" "$C" <<'P'
import json, os, subprocess, sys, time
cli, root = sys.argv[1], sys.argv[2]
log = os.path.join(root, "run/flexidon-net.log")
conf = os.path.join(root, "etc/plc/network.json")
bad = 0
def check(c, what, d=""):
    global bad
    print(("  ok   " if c else "  FAIL ") + what + ("" if c else f"  {d}")); bad += not c
def run(*a):
    open(log, "w").close()
    p = subprocess.run([cli, *a], capture_output=True, text=True, timeout=30)
    return p.returncode, p.stdout, open(log).read().splitlines()
def save(d):
    old = json.load(open(conf)) if os.path.exists(conf) else {}
    old.update(d)
    json.dump(old, open(conf, "w"))
rc, out, cmds = run("apply")
check(rc == 0 and cmds == ["hostname flexidon", "/usr/sbin/flexidon-net-if restart eth0", "/usr/sbin/flexidon-net-if restart wlan0"], "first apply: everything", cmds)
rc, out, cmds = run("apply")
check(rc == 0 and cmds == [], "nothing changed: nothing restarted", cmds)
save({"wifi": {"role": "client", "country": "IN", "client": {"ssid": "Plant-WiFi", "password": "secret-pass1", "security": "wpa2"}}})
rc, out, cmds = run("apply")
check(cmds == ["/usr/sbin/flexidon-net-if restart wlan0"], "a Wi-Fi change: only Wi-Fi restarts (the web page stays)", cmds)
save({"hostname": "line-3"})
rc, out, cmds = run("apply")
check(cmds == ["hostname line-3"], "a new device name: only the name", cmds)
save({"ethernet": {"mode": "static", "address": "10.0.0.5", "netmask": "255.255.255.0", "dns": []}})
rc, out, cmds = run("apply")
check(cmds == ["/usr/sbin/flexidon-net-if restart eth0", "/usr/sbin/flexidon-net-if restart wlan0"], "Ethernet fixed: Ethernet, and Wi-Fi (DNS moves to us)", cmds)

# safe apply: not kept -> back
import shutil
shutil.copy(conf, os.path.join(root, "etc/plc/network.prev.json"))
save({"ethernet": {"mode": "static", "address": "10.0.0.9", "netmask": "255.255.255.0", "dns": []}})
t0 = time.time()
rc, out, cmds = run("apply", "--confirm", "5")
pend = os.path.join(root, "etc/plc/network.pending")
check(rc == 0 and os.path.exists(pend) and time.time() - t0 < 2, "--confirm returns at once, the change waits")
time.sleep(2.5)
check("/usr/sbin/flexidon-net-if restart eth0" in open(log).read(), "and is applied")
st = json.loads(subprocess.run([cli, "status"], capture_output=True, text=True).stdout)
check(st["pendingSeconds"] is not None and 0 < st["pendingSeconds"] <= 5, "status: seconds left", st)
time.sleep(5)
check(not os.path.exists(pend) and json.load(open(conf))["ethernet"]["address"] == "10.0.0.5", "not kept: back to 10.0.0.5", json.load(open(conf))["ethernet"])
check(open(log).read().count("restart eth0") == 2, "and applied again")

# kept
shutil.copy(conf, os.path.join(root, "etc/plc/network.prev.json"))
save({"ethernet": {"mode": "dhcp"}})
run("apply", "--confirm", "5")
rc, out, cmds = run("keep")
time.sleep(6.5)
check(rc == 0 and not os.path.exists(pend) and json.load(open(conf))["ethernet"]["mode"] == "dhcp" and open(log).read().count("restart eth0") <= 1,
      "kept: stays, nothing undone", open(log).read())

# undo now
shutil.copy(conf, os.path.join(root, "etc/plc/network.prev.json"))
save({"hostname": "other"})
run("apply", "--confirm", "30")
time.sleep(1.5)
rc, out, cmds = run("undo")
check(rc == 0 and json.load(open(conf))["hostname"] == "line-3" and "hostname line-3" in cmds and not os.path.exists(pend), "undo: back at once", cmds)

# the display applies while a web change waits: kept as it is now
shutil.copy(conf, os.path.join(root, "etc/plc/network.prev.json"))
save({"hostname": "web-name"})
run("apply", "--confirm", "30")
time.sleep(1.5)
rc, out, cmds = run("apply")
check(not os.path.exists(pend) and not os.path.exists(os.path.join(root, "etc/plc/network.prev.json")) and json.load(open(conf))["hostname"] == "web-name",
      "a change from the display keeps the waiting one")

# restart with a change waiting: undone at boot
shutil.copy(conf, os.path.join(root, "etc/plc/network.prev.json"))
save({"hostname": "unkept"})
open(pend, "w").write("deadline=%d\npid=999999\n" % (time.time() + 50))
rc, out, cmds = run("boot")
check(json.load(open(conf))["hostname"] == "web-name" and "hostname web-name" in cmds and "/usr/sbin/flexidon-net-if up wlan0" in cmds and not os.path.exists(pend),
      "boot: an unkept change is undone, Wi-Fi brought up", cmds)
rc, out, cmds = run("boot")
check("/usr/sbin/flexidon-net-if restart eth0" not in cmds, "boot: Ethernet left alone when its file did not change", cmds)

# scan, status
rc, out, cmds = run("scan")
s = json.loads(out)
check([(n["ssid"], n["signal"], n["security"]) for n in s["networks"]] == [("Plant-WiFi", -48, "wpa2"), ("New-WPA3", -66, "wpa3"), ("Office Guest", -71, "open")],
      "scan: by signal, each name once, security, odd bytes decoded", s)
check(cmds == ["ip link set wlan0 up"], "scan: the adapter is switched on for it (it was off)", cmds)
st = json.loads(subprocess.run([cli, "status"], capture_output=True, text=True).stdout)
check(st["wifi"]["state"] == "connected" and st["wifi"]["ssid"] == "Plant-WiFi" and st["wifi"]["signal"] == -52, "status: connected, name, signal", st)
check(st["can"] == [{"name": "can0", "state": "down"}], "status: CAN interfaces listed", st)
cfg = json.load(open(conf)); cfg["wifi"]["role"] = "hotspot"; cfg["wifi"]["hotspot"] = {"password": "commission1"}; json.dump(cfg, open(conf, "w"))
st = json.loads(subprocess.run([cli, "status"], capture_output=True, text=True).stdout)
check(st["wifi"]["state"] == "hotspot" and st["wifi"]["clients"] == 1 and st["wifi"]["ssid"] == "FlexiDon-1ACF", "status: hotspot with one device", st)
rc, out, cmds = run("scan")
check(rc == 1 and "hotspot" in json.loads(out)["error"], "no scan while the hotspot is on")
print(f"flexidon-net: {'ALL PASS' if not bad else 'FAILED'}")
sys.exit(1 if bad else 0)
P
unset FLEXIDON_ROOT

echo "== DNS order: dhcpcd's own ordering with dhcpcd.enter-hook"
HOOKS="$(ls "$HERE"/../../../build/tmp/work/*/dhcpcd/*/image/usr/libexec/dhcpcd-run-hooks 2>/dev/null | tail -1)"
if [ -z "$HOOKS" ]; then echo "  skip (bitbake dhcpcd once)"; else
    mkdir -p "$W/rc"; touch "$W/rc/eth0.dhcp" "$W/rc/wlan0.dhcp" "$W/rc/wlan0.ra"
    got="$(sh -c '. "$1"; interface_order="lo wlan0"; . "$2"; list_interfaces "$3"' _ \
        <(sed -n '/^uniqify()/,/^}/p; /^list_interfaces()/,/^}/p' "$HOOKS") "$N/dhcpcd.enter-hook" "$W/rc")"
    [ "${got%% *}" = eth0.dhcp ] && echo "  ok   Wi-Fi's dhcpcd lists Ethernet first: $got" || { echo "  FAIL order: $got"; exit 1; }
fi

echo "== REST: /api/config/network from the real firmware"
# the sandbox only writes its log folder (/var/log inside): the device's root goes there
RT="$W/stack/log/root"
mkdir -p "$RT/etc/plc" "$RT/proc" "$RT/sys/class/net/wlan0" "$RT/run"
echo raspberrypi > "$RT/etc/hostname"; printf 'Serial\t\t: 0000000012801acf\n' > "$RT/proc/cpuinfo"; echo 0x1003 > "$RT/sys/class/net/wlan0/flags"
FLEXIDON_ROOT=/var/log/root FLEXIDON_NET_DRYRUN=1 "$HERE/../mqtt/host/stack.sh" "$W/stack" > "$W/stack.log" 2>&1 &
python3 "$HERE/net_api_check.py" http://127.0.0.1:5080 "$RT"
echo "ALL PASS"
