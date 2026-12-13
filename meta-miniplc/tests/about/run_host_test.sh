#!/usr/bin/env bash
# About screens on the PC: the reader (flexidon_about) under sanitizers against a
# folder made like an image build (make_root.sh), the release script, then
# GET /api/system/about of the real plc-firmware in the sandbox of tests/mqtt/host/stack.sh.
# Needs gcc, cmake, bwrap and one image build (json-c and civetweb source, mosquitto-native).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
R="$(cd "$HERE/../../recipes-miniplc" && pwd)"
W="$(mktemp -d /tmp/about-test.XXXXXX)"
trap 'kill $(jobs -p) 2>/dev/null; [ -n "${KEEP:-}" ] || rm -rf "$W"' EXIT

"$HERE/make_root.sh" "$W/root" abc1234
mkdir -p "$W/root/proc/device-tree" "$W/root/sys/class/net/eth0" "$W/pid"
grep -q 'PARTS="dlms-poller:r' "$W/root/etc/flexidon-release" && echo "  ok   release script: parts listed" || { echo "  FAIL release script"; cat "$W/root/etc/flexidon-release"; exit 1; }
gcc -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I"$R/about-common" \
    -o "$W/about_test" "$HERE/about_test.c" "$R/about-common/flexidon_about.c"
"$W/about_test" "$W/root" "$W/pid"

echo "== REST: GET /api/system/about from the real firmware"
CACHE="${PLC_TEST_CACHE:-/tmp/plc-test-jsonc}"
if [ ! -f "$CACHE/lib/libjson-c.a" ]; then          # as tests/mqtt/run_host_test.sh, from the Yocto download
    (cd "$W" && tar xzf "$(ls "$HERE"/../../../build/downloads/json-c-*.tar.gz | head -1)" &&
     cmake -S json-c-* -B jb -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_SHARED_LIBS=OFF -DDISABLE_WERROR=ON \
         -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$CACHE" -DCMAKE_C_FLAGS=-std=gnu11 >/dev/null 2>&1 &&
     cmake --build jb -j4 >/dev/null 2>&1 && cmake --install jb >/dev/null 2>&1)
fi
"$HERE/make_root.sh" "$W/rest" def5678
mkdir -p "$W/stack"
FLEXIDON_ROOT="$W/rest" "$HERE/../mqtt/host/stack.sh" "$W/stack" > "$W/stack.log" 2>&1 &
python3 - "$W/rest" <<'P'
import json, sys, time, urllib.request
root = sys.argv[1]
for _ in range(240):
    try:
        a = json.load(urllib.request.urlopen("http://127.0.0.1:5080/api/system/about", timeout=2)); break
    except OSError:
        time.sleep(0.5)
else:
    sys.exit("  FAIL the firmware did not answer")
bad = 0
def check(c, what, d=""):
    global bad
    print(("  ok   " if c else "  FAIL ") + what + ("" if c else f" {d}")); bad += not c
check(a["product"] == "FlexiDon iX" and a["version"] == "1.2.0" and a["release"] and a["commit"] == "def5678", "product, version, commit", a)
check(a["buildTime"] == "2026-12-13T05:12:00Z" and a["partsDiffer"] == 0 and len(a["parts"]) == 8, "build time, 8 parts as built")
p = {x["id"]: x for x in a["parts"]}
check(p["plc-firmware"]["running"] is False and p["mini-plc-web"]["running"] is None and p["mqtt-publisher"]["services"] == [True, True],
      "running: MQTT both (init scripts), web none", {k: (v["running"], v["services"]) for k, v in p.items()})
check(a["license"] == "MIT" and "GPL-2.0" in a["licenseNote"] and len(a["credits"]) == 8, "license and credits")
check(a["kernel"] and isinstance(a["realtime"], bool), "kernel")
v = json.load(urllib.request.urlopen("http://127.0.0.1:5080/api/system/version"))
s = json.load(urllib.request.urlopen("http://127.0.0.1:5080/api/status"))
check(v["firmware"] == "1.2.0" and s["fw_version"] == "1.2.0", "/api/system/version and /api/status say 1.2.0", (v, s))
print(f"about rest: {'ALL PASS' if not bad else 'FAILED'}")
sys.exit(1 if bad else 0)
P
echo "ALL PASS"
