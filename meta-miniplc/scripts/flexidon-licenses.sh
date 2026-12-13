#!/bin/sh
# Copies the license texts of every component in an image to DEST, one folder per
# recipe, plus the manifest, for the open-source licenses page:
#   flexidon-licenses.sh MANIFEST LICENSE_DIR DEST
# MANIFEST: the image's license.manifest; LICENSE_DIR: deploy/licenses (one folder per
# recipe). Yocto's COPY_LIC_DIRS makes a folder per package instead, which repeats the
# kernel's license for every kernel module.
set -eu
man=$1 lic=$2 dest=$3
[ -f "$man" ] || { echo "flexidon-licenses: no manifest $man" >&2; exit 1; }
rm -rf "$dest"
mkdir -p "$dest"
cp "$man" "$dest/license.manifest"
for r in $(sed -n 's/^RECIPE NAME: //p' "$man" | sort -u); do
    [ -d "$lic/$r" ] || { echo "flexidon-licenses: no license folder for $r" >&2; continue; }
    mkdir -p "$dest/$r"
    for f in "$lic/$r"/*; do
        n=${f##*/}
        [ "$n" = recipeinfo ] || [ ! -f "$f" ] || cp -L "$f" "$dest/$r/$n"
    done
done
chmod -R u=rwX,go=rX "$dest"
