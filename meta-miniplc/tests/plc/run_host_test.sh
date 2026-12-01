#!/usr/bin/env bash
# PLC tests on this PC, no Pi needed: language, program images, runtime.
# Builds json-c from the BitBake download (needs cmake). FUZZ = random projects.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER="$(cd "$HERE/../.." && pwd)"
SRC="$LAYER/recipes-miniplc/plc-runtime/files"
POOL="$LAYER/recipes-miniplc/libmdcu-pool/files"
CACHE="${PLC_TEST_CACHE:-/tmp/plc-test-jsonc}"
OUT="$(mktemp -d)"; trap 'rm -rf "$OUT"' EXIT
cd "$OUT"

if [ ! -f "$CACHE/lib/libjson-c.a" ]; then
    tar xzf "$(ls "$LAYER"/../build/downloads/json-c-*.tar.gz | head -1)"
    cmake -S json-c-* -B jb -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_SHARED_LIBS=OFF -DDISABLE_WERROR=ON \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$CACHE" -DCMAKE_C_FLAGS=-std=gnu11 >/dev/null 2>&1
    cmake --build jb -j4 >/dev/null 2>&1 && cmake --install jb >/dev/null 2>&1
fi
J=(-I"$CACHE/include"); JL="$CACHE/lib/libjson-c.a"
F=(-std=gnu11 -Wall -Wextra -Werror -I"$SRC" -I"$POOL")
SAN=(-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined)
NAMES=(-DMDCU_SHM_NAME='"/mdcu_plctest"' -DPLC_SHM_REAL_NAME='"/plc_rt_test"')
VM=("$SRC/plc_exec.c" "$SRC/plc_image.c" "$SRC/plc_vm.c")
gcc "${F[@]}" "${SAN[@]}" "${J[@]}" -o plcc "$SRC"/plc_compiler_main.c "$SRC"/plc_compile.c "$SRC"/plc_sim.c "${VM[@]}" "$JL" -lm
gcc "${F[@]}" "${SAN[@]}" -o image_fuzz "$HERE/host/image_fuzz.c" "${VM[@]}" -lm
gcc "${F[@]}" -O2 "${NAMES[@]}" -o plcrt "$SRC"/plc_runtime_main.c "$SRC"/plc_{scan,exchange,control,io_stub,shm}.c "${VM[@]}" \
    "$POOL"/mdcu_{pool,tag}.c -lm -lpthread -lrt
gcc "${F[@]}" -O2 "${NAMES[@]}" -o rt_tool "$HERE/host/rt_tool.c" "$SRC/plc_shm.c" "$POOL"/mdcu_{pool,tag}.c -lm -lpthread -lrt
HMI="$LAYER/recipes-miniplc/miniplc-hmi/files"
gcc "${F[@]}" "${SAN[@]}" "${J[@]}" -I"$HMI" -DMDCU_SHM_NAME='"/mdcu_plcview"' -DPLC_APPLIED_FILE="\"$OUT/applied.json\"" -o plc_view_test \
    "$HERE/host/plc_view_test.c" "$HMI/plc_view.c" "$POOL"/mdcu_{pool,tag}.c "$JL" -lm -lpthread -lrt
gcc "${F[@]}" "${SAN[@]}" -I"$HMI" -DPLC_SOCKET="\"$OUT/ctl.sock\"" -DPLC_CTL_TIMEOUT_S=1 -o plc_ctl_test \
    "$HERE/host/plc_ctl_test.c" "$HMI/plc_ctl.c" -lpthread

rc=0
echo "== language"; PLCC="$OUT/plcc" FUZZ="${FUZZ:-200}" python3 "$HERE/language_test.py" || rc=1
echo "== images"
python3 - > p.json <<'PY'
import json
print(json.dumps({"project": {"cycleMs": 10, "globals": [{"name": "g", "type": "INT", "retain": True}], "programs": [
 {"name": "A_ST", "lang": "ST", "vars": [{"name": "a", "type": "INT[8]"}, {"name": "i", "type": "INT"}, {"name": "t", "type": "TON"}, {"name": "c", "type": "CTUD"}],
  "source": "FOR i := 0 TO 7 DO a[i] := i; END_FOR; t(IN := io.di1, PT := T#1s); c(CU := t.Q, PV := 3); io.do1 := c.QU; g := g + a[g MOD 8]; %R7000 := 5;"}]}, "tags": []}))
PY
./plcc build p.img < p.json > /dev/null && ./image_fuzz p.img 200000 || rc=1
echo "== runtime"; PLCC="$OUT/plcc" PLCRT="$OUT/plcrt" RTTOOL="$OUT/rt_tool" python3 "$HERE/runtime_test.py" || rc=1
echo "== screen"; ./plc_view_test || rc=1; ./plc_ctl_test 2>/dev/null || rc=1
exit $rc
