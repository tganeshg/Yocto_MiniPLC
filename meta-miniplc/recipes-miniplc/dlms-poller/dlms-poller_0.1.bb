SUMMARY = "FlexiDon iX DLMS/COSEM meter poller (standalone process)"
DESCRIPTION = "Polls DLMS/COSEM smart meters and mirrors the values + status \
into the shared register pool. Runs as its own process so the Gurux.DLMS.c \
(GPL-2.0) dependency stays isolated from the MIT HMI, which reads the results \
from the pool and never links Gurux."
PR = "r5"

# This binary links gurux-dlms (GPL-2.0-only), so the combined work is GPLv2.
# The recipe/glue here is MIT like the rest of the layer.
LICENSE = "GPL-2.0-only & MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-only;md5=801f80980d171dd6425610833a22dbe6 \
                    file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# dlms_config.c/.h are shared with miniplc-hmi (../dlms-common), driver_main with
# the other drivers (../driver-common).
FILESEXTRAPATHS:prepend := "${THISDIR}/../dlms-common:${THISDIR}/../driver-common:"

SRC_URI = "file://CMakeLists.txt \
           file://dlms_poller_main.c \
           file://driver_main.c \
           file://driver_main.h \
           file://dlms_master.c \
           file://dlms_master.h \
           file://dlms_config.c \
           file://dlms_config.h \
           file://dlms_origin.h \
           file://dlms_gurux_bridge.c \
           file://dlms_gurux_bridge.h \
           file://dlms-poller.init \
           "

S = "${WORKDIR}"

inherit cmake pkgconfig update-rc.d

DEPENDS += "libmdcu-pool json-c gurux-dlms"
RDEPENDS:${PN} += "libmdcu-pool json-c gurux-dlms"

INITSCRIPT_PACKAGES = "${PN}"
INITSCRIPT_NAME:${PN} = "dlms-poller"
INITSCRIPT_PARAMS:${PN} = "defaults 92 08"

FILES:${PN} += "${sysconfdir}/init.d/dlms-poller"

do_install:append() {
    install -d ${D}${sysconfdir}/init.d
    install -m 0755 ${WORKDIR}/dlms-poller.init ${D}${sysconfdir}/init.d/dlms-poller
}

COMPATIBLE_MACHINE = "^rpi$"

# About screens: name and services of this part (classes/flexidon-part.bbclass)
inherit flexidon-part
FLEXIDON_PART_NAME = "DLMS poller"
FLEXIDON_PART_PIDFILES = "/run/dlms-poller.pid"
FLEXIDON_PART_ORDER = "70"
