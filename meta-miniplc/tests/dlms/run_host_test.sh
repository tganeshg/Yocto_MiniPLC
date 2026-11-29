#!/usr/bin/env bash
# Native end-to-end test of the dlms-poller's DLMS master against dlms_sim.py.
# Builds gurux.dlms.c + dlms_gurux_bridge.c + dlms_master.c + libmdcu-pool for
# the HOST with gcc, starts the simulator, and runs host/dlms_host_test.c
# through four scenarios.  No Pi, LVGL or json-c needed.
#
# Needs: gcc, python3 with gurux-dlms importable (see tests/README.md).
# GURUX_SRC defaults to the exact commit BitBake fetched for the gurux-dlms
# recipe (run `bitbake gurux-dlms` once); override to test another checkout.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER="$(cd "$HERE/../.." && pwd)"
TREE="$(cd "$LAYER/.." && pwd)"
POLLER="$LAYER/recipes-miniplc/dlms-poller/files"
POOL="$LAYER/recipes-miniplc/libmdcu-pool/files"
PORT="${SIM_PORT:-4075}"

GURUX_SRC="${GURUX_SRC:-$(ls -d "$TREE"/build/tmp/work/*/gurux-dlms/*/git/development 2>/dev/null | head -1)}"
[ -n "$GURUX_SRC" ] && [ -d "$GURUX_SRC/src" ] || {
    echo "gurux.dlms.c sources not found; run 'bitbake gurux-dlms' or set GURUX_SRC" >&2; exit 64; }

OUT="$(mktemp -d)"
SIM_PID=""
cleanup() { [ -n "$SIM_PID" ] && kill "$SIM_PID" 2>/dev/null || true; rm -rf "$OUT" /dev/shm/mdcu_pool_dlmstest; }
trap cleanup EXIT

echo "== build (host gcc), gurux from $GURUX_SRC"
gcc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -DDLMS_IGNORE_SERVER \
    -DMDCU_SHM_NAME='"/mdcu_pool_dlmstest"' \
    -I"$GURUX_SRC/include" -I"$POLLER" -I"$LAYER/recipes-miniplc/dlms-common" -I"$POOL" \
    -o "$OUT/dlms_host_test" \
    "$HERE/host/dlms_host_test.c" \
    "$POLLER/dlms_master.c" "$POLLER/dlms_gurux_bridge.c" \
    "$POOL/mdcu_pool.c" "$POOL/mdcu_tag.c" \
    "$GURUX_SRC"/src/*.c -lm -lrt -lpthread 2>"$OUT/build.log" || { cat "$OUT/build.log"; exit 1; }
# Surface warnings from OUR files only (Gurux's own are not ours to fix).
grep -E "(dlms_master|dlms_config|dlms_gurux_bridge|dlms_host_test)\.c.*(warning|error)" "$OUT/build.log" || true

echo "== value conversion"
gcc -std=gnu11 -O1 -g -Wall -Wextra -DMDCU_SHM_NAME='"/mdcu_pool_dlmstest"' \
    -I"$POLLER" -I"$LAYER/recipes-miniplc/dlms-common" -I"$POOL" -o "$OUT/convert" \
    "$HERE/host/dlms_convert_test.c" "$POOL/mdcu_pool.c" "$POOL/mdcu_tag.c" -lm -lrt -lpthread
"$OUT/convert"

echo "== start simulator on :$PORT"
python3 -B "$HERE/dlms_sim.py" --port "$PORT" >"$OUT/sim.log" 2>&1 &
SIM_PID=$!
for _ in $(seq 1 30); do grep -q listening "$OUT/sim.log" && break; sleep 0.2; done
grep -q listening "$OUT/sim.log" || { cat "$OUT/sim.log"; echo "simulator did not start"; exit 1; }

T="$OUT/dlms_host_test"
rc=0
run() {  # name expected_rc args...
    local name="$1" want="$2"; shift 2
    echo; echo "== $name"
    set +e; "$T" "$@"; local got=$?; set -e
    if [ "$got" -eq "$want" ]; then echo "  => ok (exit $got)"; else echo "  => FAIL: exit $got, wanted $want"; rc=1; fi
}
run "public client 16, no auth"          0 127.0.0.1 "$PORT" 16 none
run "LOW auth client 32, right password" 0 127.0.0.1 "$PORT" 32 low 12345678
run "LOW auth client 32, wrong password" 2 127.0.0.1 "$PORT" 32 low wrong-password
run "nothing listening (closed port)"    2 127.0.0.1 1 16 none

echo; [ "$rc" -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit "$rc"
