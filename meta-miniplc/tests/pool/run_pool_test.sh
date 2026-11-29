#!/usr/bin/env bash
# Build and run pool_lock_test.c on this PC, and with PI_IP set also on the Pi
# (cross-compiled with the toolchain from the libmdcu-pool work directory; run
# `bitbake libmdcu-pool` once). It uses its own shared-memory segment, so the
# services on the Pi are not touched; it keeps the CPU busy for about a minute.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER="$(cd "$HERE/../.." && pwd)"
POOL="$LAYER/recipes-miniplc/libmdcu-pool/files"
OUT="$(mktemp -d)"; trap 'rm -rf "$OUT"' EXIT
FLAGS=(-std=gnu11 -O2 -Wall -Wextra "-DMDCU_SHM_NAME=\"/mdcu_pool_locktest\"" -I"$POOL")

gcc "${FLAGS[@]}" -o "$OUT/t" "$HERE/pool_lock_test.c" -lrt -lpthread
"$OUT/t"
[ -n "${PI_IP:-}" ] || exit 0

W="$(ls -d "$LAYER"/../build/tmp/work/arm1176*/libmdcu-pool/*/ 2>/dev/null | tail -1)"
CC="$W/recipe-sysroot-native/usr/bin/arm-poky-linux-gnueabi/arm-poky-linux-gnueabi-gcc"
[ -x "$CC" ] || { echo "no cross compiler; run 'bitbake libmdcu-pool' first" >&2; exit 64; }
"$CC" --sysroot="$W/recipe-sysroot" -mcpu=arm1176jzf-s -mfpu=vfp -mfloat-abi=hard \
    "${FLAGS[@]}" -DKILLS=100 -o "$OUT/t_arm" "$HERE/pool_lock_test.c" -lrt -lpthread
O=(-o UserKnownHostsFile=/tmp/known_hosts_pi -o StrictHostKeyChecking=no -o BatchMode=yes)
echo; echo "== on the Pi ($PI_IP)"
scp -q "${O[@]}" "$OUT/t_arm" "root@$PI_IP:/tmp/pool_lock_test"
ssh "${O[@]}" "root@$PI_IP" '/tmp/pool_lock_test </dev/null; rc=$?; rm -f /tmp/pool_lock_test; exit $rc'
