#!/usr/bin/env bash
# Sensor reader on the PC, no Pi: the real sensor-reader and plc-firmware in the sandbox
# of tests/mqtt/host/stack.sh, with a fake dht11 IIO directory instead of the kernel's.
# Checks values, scale and rounding, the pool registers, a missed read, a dead sensor,
# an impossible value and a sensor that comes back. Needs gcc, cmake, bwrap.
# KEEP=1 keeps the work folder.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
R="$HERE/../../recipes-miniplc"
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

echo "-- build"
mkdir -p "$W/stack/log/iio"
gcc -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$R/libmdcu-pool/files" -I"$R/driver-common" -o "$W/stack/sensor-reader" \
    "$R/sensor-reader/files/sensor_reader_main.c" "$R/driver-common/driver_main.c" \
    "$R"/libmdcu-pool/files/mdcu_{pool,tag}.c -lpthread -lrt -lm
echo "  ok   sensor-reader builds with -Werror"
cat > "$W/stack/extra.sh" <<X
#!/bin/sh
sleep 1
SENSOR_IIO_DIR=/var/log/iio SENSOR_READ_MS=250 exec "$W/stack/sensor-reader"
X
chmod 755 "$W/stack/extra.sh"

"$HERE/../mqtt/host/stack.sh" "$W/stack" > "$W/stack.log" 2>&1 &
python3 "$HERE/sensor_api_check.py" http://127.0.0.1:5080 "$W/stack/log/iio" || { tail -n 20 "$W/stack/log/extra.log" "$W/stack.log"; exit 1; }
grep -q "found /var/log/iio/iio:device" "$W/stack/log/extra.log" && echo "  ok   log: device found again" || { echo "  FAIL log"; cat "$W/stack/log/extra.log"; exit 1; }
! grep -q "ERROR: \(Address\|Leak\|Undefined\)Sanitizer\|runtime error" "$W/stack/log/extra.log" && echo "  ok   no sanitizer reports" || { cat "$W/stack/log/extra.log"; exit 1; }
echo "ALL PASS"
