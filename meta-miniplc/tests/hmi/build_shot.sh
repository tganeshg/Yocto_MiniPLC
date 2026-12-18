#!/usr/bin/env bash
# Builds hmi_shot (the HMI drawn into pictures on this PC) into DIR. Needs one image
# build (LVGL source and lv_conf.h) and the json-c cache of tests/mqtt/run_host_test.sh.
#   build_shot.sh DIR
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
R="$(cd "$HERE/../../recipes-miniplc" && pwd)"
WORK="$(cd "$HERE/../../../build/tmp/work" && pwd)"
CACHE="${PLC_TEST_CACHE:-/tmp/plc-test-jsonc}"
D="$(mkdir -p "$1" && cd "$1" && pwd)"
LV="$(ls -d "$WORK"/arm*/lvgl/9.4.0-*/git | tail -1)"
CONF="$(ls "$WORK"/arm*/miniplc-hmi/*/recipe-sysroot/usr/include/lvgl/lv_conf.h | tail -1)"
mkdir -p "$D/inc" "$D/lv"
ln -sfn "$LV" "$D/inc/lvgl"
# the device's own settings, without the panel and touch drivers
sed -E 's/^(#define LV_USE_LINUX_FBDEV|#define LV_USE_LINUX_DRM|#define LV_USE_EVDEV|#define LV_BUILD_EXAMPLES|#define LV_BUILD_DEMOS)\s+1/\1 0/' "$CONF" > "$D/inc/lv_conf.h"
F=(-O1 -g -w -std=gnu11 -DLV_CONF_INCLUDE_SIMPLE -I"$D/inc" -I"$LV")
if [ ! -f "$D/liblvgl.a" ]; then
    find "$LV/src" -name '*.c' -print0 | xargs -0 -P "$(nproc)" -I{} sh -c 'o="$1/lv/$(echo "$2" | md5sum | cut -c1-12).o"; shift; f=$1; shift; gcc "$@" -c -o "$o" "$f"' _ "$D" {} "${F[@]}"
    ar rcs "$D/liblvgl.a" "$D"/lv/*.o
fi
H="$R/miniplc-hmi/files"
gcc "${F[@]}" -Wall -I"$H" -I"$R/libmdcu-pool/files" -I"$R/modbus-common" -I"$R/dlms-common" -I"$R/mqtt-common" -I"$R/about-common" -I"$R/net-common" -I"$R/plc-runtime/files" -I"$R/screens-common" -I"$CACHE/include" ${SHOT_DEFS:-} \
    -o "$D/hmi_shot" "$HERE/hmi_shot.c" "$H"/{modbus_view,dlms_view,plc_view,plc_ctl,mqtt_view,screens_view,flexidon_logo}.c "$R/screens-common/screens_config.c" \
    "$R/modbus-common/modbus_config.c" "$R/dlms-common/dlms_config.c" "$R/mqtt-common/mqtt_config.c" "$R/about-common/flexidon_about.c" "$R/net-common/flexidon_net.c" "$R"/libmdcu-pool/files/mdcu_{pool,tag}.c \
    "$D/liblvgl.a" "$CACHE/lib/libjson-c.a" -lpthread -lrt -lm
