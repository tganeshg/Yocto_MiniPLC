#!/usr/bin/env bash
# Screens on the display, on this PC (design 05 steps 3, 4 and 6): the real menu.c and
# screens_view.c draw test pages into pictures (tests/hmi/hmi_shot), with a test tag table
# (host/screens_pool.c) in a private /dev/shm and a fake plc-runtime socket that records
# what the display asks for. Checks what is shown and sent; the pictures stay in OUT/pics.
# Needs bwrap, gcc, python3 with PIL and one image build (LVGL source, lv_conf.h), and
# the json-c cache of tests/mqtt/run_host_test.sh.   KEEP_OUT=DIR keeps the work.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER="$(cd "$HERE/../.." && pwd)"
R="$LAYER/recipes-miniplc"
CACHE="${PLC_TEST_CACHE:-/tmp/plc-test-jsonc}"
OUT="${KEEP_OUT:-$(mktemp -d)}"; mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
[ -n "${KEEP_OUT:-}" ] || trap 'rm -rf "$OUT"' EXIT
rm -rf "$OUT/pics" "$OUT/plc.sock" "$OUT/plc_cmds.txt"
mkdir -p "$OUT/plc/screens" "$OUT/pics"

echo "== build"
SHOT_DEFS="-fsanitize=address,undefined -DSCR_CONFIG_FILE=\"$OUT/plc/screens.json\" -DSCR_PICTURE_DIR=\"$OUT/plc/screens\" -DPLC_SOCKET=\"$OUT/plc.sock\"" \
    "$LAYER/tests/hmi/build_shot.sh" "$OUT/shot"
gcc -std=gnu11 -Wall -Wextra -Werror -O1 -g -I"$R/libmdcu-pool/files" -o "$OUT/screens_pool" "$HERE/host/screens_pool.c" \
    "$R"/libmdcu-pool/files/mdcu_{pool,tag}.c -lpthread -lrt -lm

echo "== pages"
python3 - "$OUT" <<'PY'
import json, struct, sys
out = sys.argv[1]
def o(t, x, y, w, h, **kw):
    d = {"type": t, "x": x, "y": y, "w": w, "h": h}; d.update(kw); return d
pages = {"version": 1, "pages": [
  {"name": "Pump station 1", "objects": [
    o("text", 8, 4, 400, 40, text="Pump station 1", size=32),                                   # 0
    o("number", 8, 52, 220, 64, tag="modbus1.level", label="Tank level", decimals=2, size=32),  # 1
    o("number", 240, 52, 220, 64, tag="modbus1.flow", label="Flow", decimals=1, size=24),       # 2
    o("text_value", 472, 52, 236, 64, tag="meter1.id", label="Meter", size=24),                 # 3
    o("lamp", 8, 130, 220, 30, tag="io.do1", label="Pump 1 running", size=16),                  # 4
    o("lamp", 240, 130, 220, 30, tag="io.do2", label="Pump 2 running", size=16),                # 5
    o("number", 472, 124, 236, 56, tag="modbus1.temp", label="Water temperature", size=24),     # 6
    o("bar", 8, 186, 452, 44, tag="modbus1.level", label="Tank 0 to 5 m", min=0, max=5, decimals=2),  # 7
    o("button", 8, 250, 160, 56, tag="plc.run_p2", label="Pump 2", action="toggle"),           # 8
    o("button", 180, 250, 160, 56, tag="plc.count", label="Reset count", action="set", value=0, color="#b5402f"),  # 9
    o("input", 352, 244, 180, 64, tag="plc.setpoint", label="Set point", min=0, max=5, decimals=2, size=24),     # 10
    o("number", 544, 244, 164, 64, tag="plc.count", label="Count", size=24),                    # 11
    o("number", 8, 330, 300, 60, tag="plc.not_there", label="Not set up yet", size=24)]},       # 12
  {"name": "Trends", "objects": [
    o("gauge", 8, 8, 220, 220, tag="meter1.p_imp", label="Power", decimals=1, min=0, max=100,
      bands=[{"from": 0, "to": 70, "color": "#4caf50"}, {"from": 70, "to": 90, "color": "#f0a030"}, {"from": 90, "to": 100, "color": "#e53935"}]),
    o("trend", 240, 8, 468, 220, tags=["modbus1.level", "modbus1.flow"], label="Last minute", min=0, max=16, minutes=1),
    o("picture", 8, 250, 200, 120, picture="logo"),
    o("text", 240, 250, 460, 60, text="Pictures are made from a PNG or JPG on the web page.", size=16)]},
  {"name": "Empty page"}]}
json.dump(pages, open(f"{out}/pages.json", "w"))
# the same pages, one renamed: the display stays on the page of that name if it is still there
p2 = json.loads(json.dumps(pages)); p2["pages"][0]["name"] = "Renamed"; p2["pages"].insert(0, {"name": "New first"})
json.dump(p2, open(f"{out}/new.json", "w"))
open(f"{out}/broken.json", "w").write('{"pages":[{"name":"A","objects":[{"type":"bar"}]}]}')
w, h = 200, 120   # a picture as the web page makes it: blue to orange, round corners transparent
px, al = bytearray(), bytearray()
for y in range(h):
    for x in range(w):
        r, g, b = int(255 * x / w), int(120 + 80 * y / h), int(255 * (1 - x / w))
        px += struct.pack("<H", (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3))
        cx, cy = min(x, w - 1 - x), min(y, h - 1 - y)
        al.append(0 if cx < 12 and cy < 12 and (12 - cx) ** 2 + (12 - cy) ** 2 > 144 else 255)
open(f"{out}/plc/screens/logo.bin", "wb").write(b"FXP1" + struct.pack("<HHII", w, h, 1, 0) + px + al)
PY

# A fake plc-runtime: answers "ok", except for plc.count; writes down what it got.
cat > "$OUT/fake_plc.py" <<'PY'
import os, socket, sys
path, log = sys.argv[1], sys.argv[2]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); s.bind(path); s.listen(4); s.settimeout(120)
while True:
    try: c, _ = s.accept()
    except socket.timeout: break
    cmd = c.recv(256).decode().strip()
    open(log, "a").write(cmd + "\n")
    c.sendall(b"error the value does not fit plc.count\n" if "plc.count" in cmd else b"ok\n")
    c.close()
PY

shot() {   # shot NAME STOPPED ARGS...: one run of hmi_shot in a private /dev/shm
    local name=$1 stopped=$2; shift 2
    mkdir -p "$OUT/pics/$name"
    cp "$OUT/pages.json" "$OUT/plc/screens.json"
    ASAN_OPTIONS=detect_leaks=0 bwrap --dev-bind / / --tmpfs /dev/shm --unshare-pid --die-with-parent sh -c '
        "$1/screens_pool" 30 $2 > "$1/pool.log" 2>&1 & sleep 1
        d=$3; shift 3; "$0/shot/hmi_shot" "$d" 1 "$@"' "$OUT" "$OUT" "$stopped" "$OUT/pics/$name" "$@" > "$OUT/$name.out" 2> "$OUT/$name.err"
    cat "$OUT/$name.out"
}

echo "== display, PLC running"
python3 "$OUT/fake_plc.py" "$OUT/plc.sock" "$OUT/plc_cmds.txt" & FAKE=$!
shot run "" s0 st10 sk9 sk4.2 sy st8 sy st9 sy s1 sl s2 "sw$OUT/broken.json" "sw$OUT/new.json" s1
kill $FAKE 2>/dev/null || true; wait $FAKE 2>/dev/null || true
echo "== display, PLC stopped"
shot stopped stopped s0 st8 st10

echo "== checks"
python3 - "$OUT" <<'PY'
import sys
out = sys.argv[1]
bad = 0
def check(c, what, d=""):
    global bad
    print(("  ok   " if c else "  FAIL ") + what + ("" if c else f"  [{d}]"))
    bad += not c
run = {l.split()[1]: l.rstrip("\n") for l in open(f"{out}/run.out") if l.startswith("screens ")}
def st(i): return run.get(f"{i:02d}", "")
err = open(f"{out}/run.err").read()
cmds = open(f"{out}/plc_cmds.txt").read().split("\n") if __import__("os").path.exists(f"{out}/plc_cmds.txt") else []
check("screens: 3 pages, 17 objects" in err, "the HMI read the file", err[-400:])
check(st(4).endswith(" 1 0.00 to 5.00 m"), "tap the input: keypad with its limits", st(4))
check(st(5).endswith(" 1 Enter a number from 0.00 to 5.00."), "9 is refused before anything is sent", st(5))
check(st(6).endswith(" 2 Set plc.setpoint to 4.20 m?"), "4.2: the question", st(6))
check(st(7).split()[3] == "0" and "set plc.setpoint 4.2" in cmds, "Yes: sent to the PLC, closed on ok", (st(7), cmds))
check(st(8).endswith(" 2 Set plc.run_p2 to ON?"), "toggle of an OFF variable asks for ON", st(8))
check(st(9).split()[3] == "0" and "set plc.run_p2 1" in cmds, "Yes: set plc.run_p2 1", (st(9), cmds))
check(st(10).endswith(" 2 Set plc.count to 0?"), "set button: the question", st(10))
check(st(11).endswith(" 2 Not done: the value does not fit plc.count"), "the PLC refuses: its reason is shown", st(11))
check(len([c for c in cmds if c]) == 3, "nothing else was sent", cmds)
check("broken.json" not in err and "pages[0].objects[0].x: is required; the pages stay as they were" in err, "a broken file: the pages stay", err[-600:])
check(err.count("screens: 4 pages, 17 objects") == 1, "a new file: read within a second", err[-600:])
stop = [l.rstrip("\n") for l in open(f"{out}/stopped.out") if l.startswith("screens ")]
check(any("st8 is greyed out" in l for l in stop) and any("st10 is greyed out" in l for l in stop),
      "PLC stopped: buttons and inputs cannot be tapped", stop)
for f in ("run.err", "stopped.err"):
    t = open(f"{out}/{f}").read()
    check("AddressSanitizer" not in t and "runtime error" not in t, f"no memory errors ({f})")
# pictures as PNG
from PIL import Image
import glob, os
for p in sorted(glob.glob(f"{out}/pics/*/*.ppm")):
    Image.open(p).save(p[:-4] + ".png"); os.remove(p)
print("ALL PASS" if not bad else f"{bad} FAILED")
sys.exit(1 if bad else 0)
PY
echo "pictures: $OUT/pics"
