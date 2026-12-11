#!/bin/sh
# Test MQTT broker for the PC (design 03): Mosquitto built from the Yocto tree as
# mosquitto-native, so no package from the internet is needed.
#
#   meta-miniplc/tests/mqtt/broker.sh            port 1884, anonymous, all interfaces
#   PORT=1885 meta-miniplc/tests/mqtt/broker.sh   (1884: 1883 is often taken by a broker of your own)
#
# Build it once:  bitbake mosquitto-native
# Watch messages: mosquitto_sub -h 127.0.0.1 -p 1884 -t 'flexidon/#' -v
# Stops with Ctrl-C; the configuration lives in a temporary directory.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
YOCTO=$(cd "$HERE/../../.." && pwd)
C="$YOCTO/build/tmp/sysroots-components/x86_64"
BROKER="$C/mosquitto-native/usr/sbin/mosquitto"
PORT=${PORT:-1884}

if [ ! -x "$BROKER" ]; then
    echo "mosquitto-native is not built: run 'bitbake mosquitto-native' first" >&2
    exit 1
fi
LD_LIBRARY_PATH="$C/openssl-native/usr/lib:$C/cjson-native/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH

DIR=$(mktemp -d)
trap 'rm -rf "$DIR"' EXIT INT TERM
cat > "$DIR/mosquitto.conf" <<CONF
listener $PORT 0.0.0.0
allow_anonymous true
persistence false
log_dest stdout
log_type error
log_type warning
log_type notice
log_type information
connection_messages true
CONF
echo "test broker on 0.0.0.0:$PORT (Ctrl-C stops it)"
"$BROKER" -c "$DIR/mosquitto.conf"
