SUMMARY = "FlexiDon iX Modbus master (standalone process)"
DESCRIPTION = "Polls Modbus TCP / RTU devices and stores the values as tags, \
plus link status, in the shared register pool."
PR = "r2"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# modbus_config is shared with plc-firmware and miniplc-hmi, driver_main with the
# other drivers. They live in their own directories so that nothing there can
# shadow this recipe's files.
FILESEXTRAPATHS:prepend := "${THISDIR}/../modbus-common:${THISDIR}/../driver-common:"

SRC_URI = "file://CMakeLists.txt \
           file://modbus_poller_main.c \
           file://driver_main.c \
           file://driver_main.h \
           file://modbus_master.c \
           file://modbus_master.h \
           file://modbus_config.c \
           file://modbus_config.h \
           file://libmodbus_bridge.c \
           file://libmodbus_bridge.h \
           file://modbus-poller.init \
           "

S = "${WORKDIR}"

inherit cmake pkgconfig update-rc.d

DEPENDS += "libmdcu-pool json-c libmodbus"
RDEPENDS:${PN} += "libmdcu-pool json-c libmodbus"

INITSCRIPT_PACKAGES = "${PN}"
INITSCRIPT_NAME:${PN} = "modbus-poller"
INITSCRIPT_PARAMS:${PN} = "defaults 92 08"

FILES:${PN} += "${sysconfdir}/init.d/modbus-poller"

do_install:append() {
    install -d ${D}${sysconfdir}/init.d
    install -m 0755 ${WORKDIR}/modbus-poller.init ${D}${sysconfdir}/init.d/modbus-poller
}

COMPATIBLE_MACHINE = "^rpi$"

# About screens: name and services of this part (classes/flexidon-part.bbclass)
inherit flexidon-part
FLEXIDON_PART_NAME = "Modbus poller"
FLEXIDON_PART_PIDFILES = "/run/modbus-poller.pid"
FLEXIDON_PART_ORDER = "60"
