#!/usr/bin/env bash
# MQTT tests on this PC, no Pi needed (design 03): settings parser and checks,
# when publish rules fire (JSON and Sparkplug), and the real mqtt-publisher against the test broker
# with a test pool. Builds json-c from the BitBake download (same cache as the
# PLC host test); needs `bitbake mosquitto-native` once.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER="$(cd "$HERE/../.." && pwd)"
SRC="$LAYER/recipes-miniplc/mqtt-common"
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
echo "b8:27:eb:80:1a:cf" > mac
gcc "${F[@]}" -I"$CACHE/include" -DMQC_MAC_FILE="\"$OUT/mac\"" -o config_test "$HERE/host/mqtt_config_test.c" "$SRC/mqtt_config.c" \
    "$CACHE/lib/libjson-c.a" -lm
gcc "${F[@]}" -I"$CACHE/include" -o rules_test "$HERE/host/mqtt_rules_test.c" "$SRC/mqtt_rules.c" -lm
gcc "${F[@]}" -I"$LAYER/recipes-miniplc/mqtt-publisher/files" -o queue_test "$HERE/host/mqtt_queue_test.c" "$LAYER/recipes-miniplc/mqtt-publisher/files/mqtt_queue.c"
gcc "${F[@]}" -I"$LAYER/recipes-miniplc/mqtt-publisher/files" -o spb_encode_test "$HERE/host/spb_encode_test.c" "$LAYER/recipes-miniplc/mqtt-publisher/files/spb_encode.c"

R="$LAYER/recipes-miniplc"
MQ="$LAYER/../build/tmp/sysroots-components/x86_64/mosquitto-native/usr"
[ -f "$MQ/include/mosquitto.h" ] || { echo "run 'bitbake mosquitto-native' first"; exit 1; }
POOL=(-DMDCU_SHM_NAME='"/mdcu_mqtttest"' -I"$R/libmdcu-pool/files" "$R/libmdcu-pool/files/mdcu_pool.c" "$R/libmdcu-pool/files/mdcu_tag.c")
gcc "${F[@]}" -DMQC_TLS_DIR="\"$OUT/tls\"" -DMQC_SPB_TLS_DIR="\"$OUT/spb-tls\"" -DMQC_SPB_BDSEQ_FILE="\"$OUT/bdseq\"" -I"$CACHE/include" -I"$R/mqtt-publisher/files" -I"$R/driver-common" -I"$MQ/include" -o mqtt-publisher \
    "$R"/mqtt-publisher/files/{mqtt_publisher_main,mqtt_link,mqtt_queue,mqtt_source,spb_node,spb_encode}.c "$SRC"/mqtt_{config,rules}.c \
    "$R/driver-common/driver_main.c" "${POOL[@]}" "$CACHE/lib/libjson-c.a" \
    -L"$MQ/lib" -lmosquitto -Wl,-rpath,"$MQ/lib" -lssl -lcrypto -lpthread -lrt -lm
gcc "${F[@]}" -o pool_tool "$HERE/host/pool_tool.c" "${POOL[@]}" -lpthread -lrt -lm
gcc "${F[@]}" -I"$CACHE/include" -I"$R/mqtt-publisher/files" -I"$MQ/include" -o link_tool "$HERE/host/link_tool.c" \
    "$R"/mqtt-publisher/files/mqtt_{link,queue}.c "$SRC/mqtt_config.c" "$CACHE/lib/libjson-c.a" \
    -L"$MQ/lib" -lmosquitto -Wl,-rpath,"$MQ/lib" -lssl -lcrypto -lpthread -lm
rm -f /dev/shm/mdcu_mqtttest*

rc=0
echo "== settings"; ./config_test "$OUT" || rc=1
echo "== rules"; ./rules_test || rc=1
echo "== queue"; ./queue_test || rc=1
echo "== sparkplug encoder"; ./spb_encode_test || rc=1; python3 "$HERE/spb_check.py" "$OUT/spb_encode_test" || rc=1
echo "== publisher"; python3 "$HERE/publisher_test.py" "$OUT/mqtt-publisher" "$OUT/pool_tool" "$MQ/bin" "$OUT" || rc=1
echo "== tls"; python3 "$HERE/tls_test.py" "$OUT/mqtt-publisher" "$MQ/bin" "$OUT" || rc=1
echo "== outage"; python3 "$HERE/outage_test.py" "$OUT/link_tool" "$MQ/bin" "$OUT" || rc=1
echo "== two links"; python3 "$HERE/links_test.py" "$OUT/link_tool" "$MQ/bin" "$OUT" || rc=1
rm -f /dev/shm/mdcu_mqtttest*
echo "== sparkplug"; python3 "$HERE/spb_test.py" "$OUT/mqtt-publisher" "$OUT/pool_tool" "$MQ/bin" "$OUT" || rc=1
echo "== sparkplug rules"; python3 "$HERE/spb_rules_test.py" "$OUT/mqtt-publisher" "$OUT/pool_tool" "$MQ/bin" "$OUT" || rc=1
rm -f /dev/shm/mdcu_mqtttest*
echo "== two services over REST"; python3 "$HERE/stack_test.py" "$OUT/st" || rc=1
[ $rc = 0 ] && echo "ALL PASS" || echo "FAILED"
exit $rc
