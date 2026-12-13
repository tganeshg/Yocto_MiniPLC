#!/bin/sh
# Writes ROOT/etc/flexidon-release: the product version, when and from which commit
# the software was built, and the build of each part as installed then (from
# ROOT/usr/share/flexidon/parts). The About screens compare the parts with it to
# show a part that was replaced later.
#
#   flexidon-release.sh ROOT VERSION COMMIT [BUILD_TIME]
#
# Called by the image (rpi-test-image.bbappend); also run on a device after parts
# were copied on by hand (ROOT=/). POSIX sh, works with busybox.
set -e
root=$1 version=$2 commit=$3 when=${4:-$(date -u +%Y-%m-%dT%H:%M:%SZ)}
[ -n "$root" ] && [ -n "$version" ] && [ -n "$commit" ] || { echo "usage: $0 ROOT VERSION COMMIT [BUILD_TIME]" >&2; exit 2; }
parts=""
for f in "$root"/usr/share/flexidon/parts/*; do
    [ -f "$f" ] || continue
    b=$(sed -n 's/^build=//p' "$f")
    parts="$parts ${f##*/}:$b"
done
mkdir -p "$root/etc"
cat > "$root/etc/flexidon-release" <<EOF
PRODUCT="FlexiDon iX"
VERSION="$version"
BUILD_TIME="$when"
COMMIT="$commit"
PARTS="${parts# }"
EOF
chmod 0644 "$root/etc/flexidon-release"
