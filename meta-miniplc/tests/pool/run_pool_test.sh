#!/usr/bin/env bash
# Build and run the libmdcu-pool tests (pool_lock_test.c, tag_test.c) on this PC,
# and with PI_IP set also on the Pi (cross-compiled with the toolchain BitBake left
# in the work directory of some recipe). They use their
# own shared-memory segments, so the services on the Pi are not touched; the CPU
# is busy for about a minute.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER="$(cd "$HERE/../.." && pwd)"
POOL="$LAYER/recipes-miniplc/libmdcu-pool/files"
OUT="$(mktemp -d)"; trap 'rm -rf "$OUT"' EXIT
TESTS=(pool_lock_test tag_test)
FLAGS=(-std=gnu11 -O2 -Wall -Wextra -I"$POOL")
rc=0

for t in "${TESTS[@]}"; do
    gcc "${FLAGS[@]}" "-DMDCU_SHM_NAME=\"/mdcu_$t\"" -o "$OUT/$t" "$HERE/$t.c" -lrt -lpthread -lm
    "$OUT/$t" || rc=1
    echo
done
[ -n "${PI_IP:-}" ] || exit $rc

CC="$(ls "$LAYER"/../build/tmp/work/arm1176*/*/*/recipe-sysroot-native/usr/bin/arm-poky-linux-gnueabi/arm-poky-linux-gnueabi-gcc 2>/dev/null | head -1)"
[ -x "$CC" ] || { echo "no cross compiler; run 'bitbake -c compile -f libmdcu-pool' first" >&2; exit 64; }
W="${CC%%/recipe-sysroot-native/*}"
O=(-o UserKnownHostsFile=/tmp/known_hosts_pi -o StrictHostKeyChecking=no -o BatchMode=yes)
echo "######## on the Pi ($PI_IP)"
for t in "${TESTS[@]}"; do
    "$CC" --sysroot="$W/recipe-sysroot" -mcpu=arm1176jzf-s -mfpu=vfp -mfloat-abi=hard \
        "${FLAGS[@]}" "-DMDCU_SHM_NAME=\"/mdcu_$t\"" -DKILLS=100 -o "$OUT/$t.arm" "$HERE/$t.c" -lrt -lpthread -lm
    scp -q "${O[@]}" "$OUT/$t.arm" "root@$PI_IP:/tmp/$t"
    ssh "${O[@]}" "root@$PI_IP" "/tmp/$t </dev/null; rc=\$?; rm -f /tmp/$t; exit \$rc" || rc=1
    echo
done
exit $rc
