#!/usr/bin/env bash
# Screens tests on this PC, no Pi needed (design 05): the screens.json parser and
# its checks, write back, load and save; then the REST calls of the real firmware in the
# sandbox of tests/mqtt/host/stack.sh. Builds json-c from the BitBake download (same
# cache as the PLC and MQTT host tests). The REST part needs bwrap and one image build
# (civetweb source, mosquitto-native), as tests/mqtt/run_host_test.sh. KEEP_OUT=DIR keeps the work.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER="$(cd "$HERE/../.." && pwd)"
SRC="$LAYER/recipes-miniplc/screens-common"
CACHE="${PLC_TEST_CACHE:-/tmp/plc-test-jsonc}"
OUT="${KEEP_OUT:-$(mktemp -d)}"; mkdir -p "$OUT"; [ -n "${KEEP_OUT:-}" ] || trap 'rm -rf "$OUT"' EXIT
cd "$OUT"

if [ ! -f "$CACHE/lib/libjson-c.a" ]; then
    tar xzf "$(ls "$LAYER"/../build/downloads/json-c-*.tar.gz | head -1)"
    cmake -S json-c-* -B jb -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_SHARED_LIBS=OFF -DDISABLE_WERROR=ON \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$CACHE" -DCMAKE_C_FLAGS=-std=gnu11 >/dev/null 2>&1
    cmake --build jb -j4 >/dev/null 2>&1 && cmake --install jb >/dev/null 2>&1
fi
F=(-std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I"$SRC" -I"$HERE/host")
gcc "${F[@]}" -I"$CACHE/include" -o config_test "$HERE/host/screens_config_test.c" "$SRC/screens_config.c" \
    "$CACHE/lib/libjson-c.a" -lm
mkdir -p files
echo "== screens_config"
./config_test "$OUT/files"

echo "== REST (firmware in the sandbox)"
ST="$OUT/stack"
mkdir -p "$ST/etc-plc/plc"
# an applied PLC program with three variables, for the type checks of buttons and inputs
cat > "$ST/etc-plc/plc/applied.json" <<'JSON'
{"report": {"plcTags": [
  {"id": "plc.run_p2", "type": "bool", "address": 48000},
  {"id": "plc.setpoint", "type": "f32", "address": 48002},
  {"id": "plc.count", "type": "u16", "address": 48004}]}}
JSON
"$LAYER/tests/mqtt/host/stack.sh" "$ST" > "$OUT/stack.log" 2>&1 &
STACK=$!
stop_stack() { kill "$STACK" 2>/dev/null || true; wait "$STACK" 2>/dev/null || true; }
trap 'stop_stack; [ -n "${KEEP_OUT:-}" ] || rm -rf "$OUT"' EXIT
python3 "$HERE/rest_check.py" http://127.0.0.1:5080 "$ST/etc-plc" || { tail -20 "$ST/log/plc_firmware.log"; exit 1; }
if grep -q "ERROR: AddressSanitizer\|runtime error:" "$ST/log/plc_firmware.log"; then grep -A20 "AddressSanitizer\|runtime error" "$ST/log/plc_firmware.log" | head -40; exit 1; fi
echo "ALL PASS"
