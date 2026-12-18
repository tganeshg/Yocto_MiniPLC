#!/usr/bin/env bash
# The device's MQTT side on this PC, for tests and for trying the web pages without a
# Pi (design 04): the real plc-firmware, init scripts and mqtt-publisher with their
# real paths, in a bwrap sandbox with its own /etc, /run, /var and /dev/shm. No root.
#
#   stack.sh DIR     builds into DIR, then runs until stopped. REST on 127.0.0.1:5080,
#                    settings in DIR/etc-plc, logs in DIR/log. If DIR/extra.sh
#                    exists it runs inside too (tests/hmi/hmi_shot, for example).
#                    Network settings: flexidon-net in a dry run (the PC's network is never
#                    touched; commands go to ROOT/run/flexidon-net.log) with the made-up
#                    Wi-Fi of tests/net/fake_iw.sh, unless FLEXIDON_NET_* are set.
# Needs bwrap, start-stop-daemon, gcc, openssl and one image build (civetweb source,
# mosquitto-native), and the json-c cache of run_host_test.sh.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER="$(cd "$HERE/../../.." && pwd)"
R="$LAYER/recipes-miniplc"
BUILD="$(cd "$LAYER/../build" && pwd)"
CACHE="${PLC_TEST_CACHE:-/tmp/plc-test-jsonc}"
MQ="$BUILD/tmp/sysroots-components/x86_64/mosquitto-native/usr"
W="$(mkdir -p "$1" && cd "$1" && pwd)"
mkdir -p "$W/etc-plc" "$W/log" "$W/init.d"

CIVET="$W/civetweb"
if [ ! -f "$CIVET/src/civetweb.c" ]; then
    REV="$(git -C "$BUILD/downloads/git2/github.com.civetweb.civetweb.git" rev-parse 4b440a3399^{commit})"
    mkdir -p "$CIVET"
    git -C "$BUILD/downloads/git2/github.com.civetweb.civetweb.git" archive "$REV" src include | tar x -C "$CIVET"
fi
[ -f "$W/civetweb.o" ] || gcc -O1 -w -DNO_SSL -DNO_CGI -DNO_FILES -I"$CIVET/include" -c -o "$W/civetweb.o" "$CIVET/src/civetweb.c"
F=(-std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-result -Wno-format-truncation -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I"$CACHE/include" -I"$R/libmdcu-pool/files")
POOL=("$R"/libmdcu-pool/files/mdcu_{pool,tag}.c)
S="$R/plc-firmware-src"
gcc "${F[@]}" -I"$S" -I"$CIVET/include" -I"$R/about-common" -I"$R/net-common" -I"$R/mqtt-common" -I"$R/modbus-common" -I"$R/dlms-common" -I"$R/plc-runtime/files" -I"$R/screens-common" \
    -o "$W/plc_firmware" "$S"/plc_main.c "$S"/api/*.c "$S"/config/*.c "$S"/core/*.c "$R/mqtt-common/mqtt_config.c" "$R/about-common/flexidon_about.c" "$R/net-common/flexidon_net.c" \
    "$R/modbus-common/modbus_config.c" "$R/screens-common/screens_config.c" "$R/plc-runtime/files/plc_shm.c" "${POOL[@]}" "$W/civetweb.o" "$CACHE/lib/libjson-c.a" -lpthread -lrt -lm -ldl
gcc "${F[@]}" -I"$R/mqtt-common" -I"$R/mqtt-publisher/files" -I"$R/driver-common" -I"$MQ/include" -o "$W/mqtt-publisher" \
    "$R"/mqtt-publisher/files/*.c "$R"/mqtt-common/*.c "$R/driver-common/driver_main.c" "${POOL[@]}" "$CACHE/lib/libjson-c.a" \
    -L"$MQ/lib" -lmosquitto -Wl,-rpath,"$MQ/lib" -lssl -lcrypto -lpthread -lrt -lm

gcc "${F[@]}" -I"$R/net-common" -o "$W/flexidon-net" "$R/net-common/flexidon_net_cli.c" "$R/net-common/flexidon_net.c" "$CACHE/lib/libjson-c.a"
export FLEXIDON_NET_CLI="${FLEXIDON_NET_CLI:-$W/flexidon-net}" FLEXIDON_NET_DRYRUN="${FLEXIDON_NET_DRYRUN-1}"
export FLEXIDON_NET_IW="${FLEXIDON_NET_IW:-$LAYER/tests/net/fake_iw.sh}"

# The real init scripts; only the program's folder differs.
for s in mqtt-publisher sparkplug-publisher; do
    sed "s|^DAEMON=/usr/bin/|DAEMON=$W/|" "$R/mqtt-publisher/files/$s.init" > "$W/init.d/$s"
    chmod 755 "$W/init.d/$s"
done
echo "ready to start"
exec bwrap --ro-bind / / --dev /dev --tmpfs /dev/shm --proc /proc --tmpfs /run --tmpfs /var --dir /var/lib --dir /var/log --tmpfs /etc \
    --ro-bind /etc/ssl /etc/ssl --ro-bind /etc/passwd /etc/passwd --ro-bind /etc/group /etc/group --ro-bind /etc/ld.so.cache /etc/ld.so.cache \
    --ro-bind /etc/hosts /etc/hosts --symlink ../usr/share/zoneinfo/UTC /etc/localtime \
    --bind "$W/etc-plc" /etc/plc --bind "$W/log" /var/log --ro-bind "$W/init.d" /etc/init.d \
    --unshare-user --uid 0 --gid 0 --unshare-pid --die-with-parent \
    sh -c "/etc/init.d/mqtt-publisher start; /etc/init.d/sparkplug-publisher start; [ -x '$W/extra.sh' ] && '$W/extra.sh' >/var/log/extra.log 2>&1 & exec '$W/plc_firmware' 2>>/var/log/plc_firmware.log"
