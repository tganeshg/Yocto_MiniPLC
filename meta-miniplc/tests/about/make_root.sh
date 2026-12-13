#!/bin/sh
# Makes ROOT/usr/share/flexidon/parts, ROOT/etc/flexidon-release, ROOT/etc/flexidon-device
# and ROOT/usr/share/flexidon/licenses as an image build would (classes/flexidon-part.bbclass,
# scripts/flexidon-release.sh, scripts/flexidon-licenses.sh, rpi-test-image.bbappend), from
# the recipes and three made-up license folders, for tests on the PC: FLEXIDON_ROOT=ROOT.
# ROOT/run/flexidon-ip stands in for eth0's address.
#   make_root.sh ROOT [COMMIT]
set -e
L="$(cd "$(dirname "$0")/../.." && pwd)"
root=$1 commit=${2:-test}
ver=$(sed -n 's/^FLEXIDON_VERSION = "\(.*\)"/\1/p' "$L/conf/layer.conf")
mkdir -p "$root/usr/share/flexidon/parts"
for bb in $(grep -l "^inherit flexidon-part" "$L"/recipes-miniplc/*/*.bb); do
    pn=$(basename "$bb" | sed 's/_[^_]*\.bb$//')
    get() { sed -n "s/^$1 = \"\(.*\)\"/\1/p" "$bb"; }
    printf 'name=%s\nversion=%s\nbuild=%s\norder=%s\npidfiles=%s\n' "$(get FLEXIDON_PART_NAME)" "$ver" "$(get PR)" \
        "$(get FLEXIDON_PART_ORDER)" "$(get FLEXIDON_PART_PIDFILES)" > "$root/usr/share/flexidon/parts/$pn"
done
sh "$L/scripts/flexidon-release.sh" "$root" "$ver" "$commit" 2026-12-13T05:12:00Z
cp "$L/recipes-miniplc/about-common/flexidon-device" "$root/etc/flexidon-device"
mkdir -p "$root/run" && echo 10.42.0.252 > "$root/run/flexidon-ip"

# licenses as deploy/licenses has them: per recipe, generic texts, recipeinfo
lic="$root/../lic-deploy"
rm -rf "$lic" && mkdir -p "$lic/busybox" "$lic/gurux-dlms" "$lic/json-c" "$lic/LIC"
printf 'GNU GENERAL PUBLIC LICENSE\nVersion 2, June 1991\n' > "$lic/LIC/GPL-2.0-only"
ln -s ../LIC/GPL-2.0-only "$lic/busybox/generic_GPL-2.0-only"
printf 'BusyBox is distributed under version 2 of the GPL.\n' > "$lic/busybox/LICENSE.0"
cp "$lic/LIC/GPL-2.0-only" "$lic/gurux-dlms/generic_GPL-2.0-only"
printf 'Copyright (c) 2009-2012 Eric Haszlakiewicz\nPermission is hereby granted, free of charge\n' > "$lic/json-c/COPYING"
for r in busybox gurux-dlms json-c; do echo "LICENSE: x" > "$lic/$r/recipeinfo"; done
cat > "$lic/license.manifest" <<'M'
PACKAGE NAME: busybox
PACKAGE VERSION: 1.35.0
RECIPE NAME: busybox
LICENSE: GPL-2.0-only & bzip2-1.0.4

PACKAGE NAME: busybox-syslog
PACKAGE VERSION: 1.35.0
RECIPE NAME: busybox
LICENSE: GPL-2.0-only

PACKAGE NAME: libjson-c5
PACKAGE VERSION: 0.15
RECIPE NAME: json-c
LICENSE: MIT

PACKAGE NAME: gurux-dlms
PACKAGE VERSION: 9.0+git0+abc
RECIPE NAME: gurux-dlms
LICENSE: GPL-2.0-only

PACKAGE NAME: nolicdir
PACKAGE VERSION: 1.0
RECIPE NAME: nolicdir
LICENSE: MIT
M
sh "$L/scripts/flexidon-licenses.sh" "$lic/license.manifest" "$lic" "$root/usr/share/flexidon/licenses" 2>/dev/null
