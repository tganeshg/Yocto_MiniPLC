#!/bin/sh
# Makes ROOT/usr/share/flexidon/parts and ROOT/etc/flexidon-release as an image build
# would (classes/flexidon-part.bbclass, scripts/flexidon-release.sh), from the recipes,
# for tests on the PC: FLEXIDON_ROOT=ROOT.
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
