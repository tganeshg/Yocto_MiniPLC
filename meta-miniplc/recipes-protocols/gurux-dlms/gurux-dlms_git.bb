SUMMARY  = "Gurux DLMS/COSEM library for C (client + server)"
DESCRIPTION = "ANSI C implementation of DLMS/COSEM (IEC 62056) from Gurux. \
Used by miniplc-hmi (via a bridge shim, like libmodbus_bridge) as the DLMS \
client for reading smart meters."
HOMEPAGE = "https://github.com/Gurux/GuruxDLMS.c"
SECTION  = "libs"

# !! GPL-2.0-only (no "or later"). Gurux is dual-licensed: the GPL terms
# below apply unless a commercial license is bought from Gurux
# (https://gurux.fi/OpenSource). Anything that links this library (i.e.
# miniplc-hmi) is a combined work under those terms when distributed.
LICENSE = "GPL-2.0-only"
LIC_FILES_CHKSUM = "file://LICENSE;md5=ea9445d9cc03d508cf6bb769d15a54ef"

# Upstream publishes no release tags; pin the exact commit.
PV = "0+git${SRCPV}"
SRCREV = "11a4fefe69b70452e00a8812a05ac97d99237c87"
SRC_URI = "git://github.com/Gurux/GuruxDLMS.c.git;protocol=https;branch=master"

S = "${WORKDIR}/git"

# Upstream only ships a static-lib makefile for the host, so build the
# shared library directly.  Default (malloc) configuration: the Pi has
# 512 MB RAM, so no DLMS_IGNORE_MALLOC / microcontroller defines.
#   * DLMS_IGNORE_SERVER: we only need the client.  server.c expects the
#     application to supply svr_*() callbacks; left in, the .so builds (shared
#     libs may have undefined symbols) but nothing can link against it.
#     -Wl,-z,defs makes that class of mistake fail here instead.
#   * soname is 0 — upstream has no stable ABI, bump on every SRCREV change
#     that alters public headers.
#   * Consumers must pass the same DLMS_IGNORE_SERVER define: the headers
#     change struct layouts with it (see gurux-dlms.pc Cflags).
GURUX_SONAME = "libgurux_dlms.so.0"

do_compile() {
    cd ${S}/development
    ${CC} ${CFLAGS} -std=gnu99 -fPIC -shared -DDLMS_IGNORE_SERVER \
        ${LDFLAGS} -Wl,-z,defs -Wl,-soname,${GURUX_SONAME} \
        -o libgurux_dlms.so.0.0 src/*.c -lm
}

do_install() {
    cd ${S}/development

    install -d ${D}${libdir}
    install -m 0755 libgurux_dlms.so.0.0 ${D}${libdir}/libgurux_dlms.so.0.0
    ln -sf libgurux_dlms.so.0.0 ${D}${libdir}/${GURUX_SONAME}
    ln -sf ${GURUX_SONAME}      ${D}${libdir}/libgurux_dlms.so

    # Some headers include "../include/gxignore.h", so the include/ directory
    # name has to survive: install to gurux-dlms/include/ and point pkg-config
    # at that.
    install -d ${D}${includedir}/gurux-dlms/include
    install -m 0644 include/*.h ${D}${includedir}/gurux-dlms/include/

    install -d ${D}${libdir}/pkgconfig
    # Literal paths, not pkg-config ${vars}: BitBake would expand a
    # ${libdir} written inside this shell function before the shell sees it.
    cat > ${D}${libdir}/pkgconfig/gurux-dlms.pc <<EOF
Name: gurux-dlms
Description: ${SUMMARY}
Version: 0
Libs: -L${libdir} -lgurux_dlms -lm
Cflags: -I${includedir}/gurux-dlms/include -DDLMS_IGNORE_SERVER
EOF
}

# Default PACKAGES split is right: ${PN} gets libgurux_dlms.so.*, ${PN}-dev
# gets headers, the .so link and the .pc file.
