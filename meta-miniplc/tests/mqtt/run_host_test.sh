#!/usr/bin/env bash
# MQTT tests on this PC, no Pi needed (design 03, step 1 onwards): settings
# parser and checks, and when publish rules fire. Builds json-c from the BitBake
# download (same cache as the PLC host test).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER="$(cd "$HERE/../.." && pwd)"
SRC="$LAYER/recipes-miniplc/mqtt-common"
CACHE="${PLC_TEST_CACHE:-/tmp/plc-test-jsonc}"
OUT="$(mktemp -d)"; trap 'rm -rf "$OUT"' EXIT
cd "$OUT"

if [ ! -f "$CACHE/lib/libjson-c.a" ]; then
    tar xzf "$(ls "$LAYER"/../build/downloads/json-c-*.tar.gz | head -1)"
    cmake -S json-c-* -B jb -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_SHARED_LIBS=OFF -DDISABLE_WERROR=ON \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$CACHE" -DCMAKE_C_FLAGS=-std=gnu11 >/dev/null 2>&1
    cmake --build jb -j4 >/dev/null 2>&1 && cmake --install jb >/dev/null 2>&1
fi
F=(-std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I"$SRC" -I"$HERE/host")
echo "b8:27:eb:80:1a:cf" > mac
gcc "${F[@]}" -I"$CACHE/include" -DMQC_MAC_FILE="\"$OUT/mac\"" -o config_test "$HERE/host/mqtt_config_test.c" "$SRC/mqtt_config.c" \
    "$CACHE/lib/libjson-c.a" -lm
gcc "${F[@]}" -I"$CACHE/include" -o rules_test "$HERE/host/mqtt_rules_test.c" "$SRC/mqtt_rules.c" -lm

rc=0
echo "== settings"; ./config_test "$OUT" || rc=1
echo "== rules"; ./rules_test || rc=1
[ $rc = 0 ] && echo "ALL PASS" || echo "FAILED"
exit $rc
