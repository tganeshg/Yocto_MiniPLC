SUMMARY = "FlexiDon iX MQTT publisher (standalone process)"
DESCRIPTION = "Publishes tags and registers from the shared pool to an MQTT \
broker as JSON, periodically or on bit and range triggers (design 03). The \
only binary that links libmosquitto; screens read its status from the pool."
PR = "r8"

LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# Settings parser and trigger logic are shared with plc-firmware (../mqtt-common),
# the process frame with the other drivers (../driver-common).
FILESEXTRAPATHS:prepend := "${THISDIR}/../mqtt-common:${THISDIR}/../driver-common:"

SRC_URI = "file://CMakeLists.txt \
           file://mqtt_publisher_main.c \
           file://mqtt_link.c \
           file://mqtt_link.h \
           file://spb_encode.c \
           file://spb_encode.h \
           file://spb_node.c \
           file://spb_node.h \
           file://mqtt_queue.c \
           file://mqtt_queue.h \
           file://mqtt_source.c \
           file://mqtt_source.h \
           file://mqtt_config.c \
           file://mqtt_config.h \
           file://mqtt_rules.c \
           file://mqtt_rules.h \
           file://driver_main.c \
           file://driver_main.h \
           file://mqtt-publisher.init \
           "

S = "${WORKDIR}"

inherit cmake pkgconfig update-rc.d

# libmosquitto is EPL-2.0 / EDL-1.0 (permissive); the package is libmosquitto1.
DEPENDS += "libmdcu-pool json-c mosquitto openssl"
RDEPENDS:${PN} += "libmdcu-pool json-c libmosquitto1 ca-certificates"

INITSCRIPT_PACKAGES = "${PN}"
INITSCRIPT_NAME:${PN} = "mqtt-publisher"
INITSCRIPT_PARAMS:${PN} = "defaults 93 07"

FILES:${PN} += "${sysconfdir}/init.d/mqtt-publisher"

do_install:append() {
    install -d ${D}${sysconfdir}/init.d
    install -m 0755 ${WORKDIR}/mqtt-publisher.init ${D}${sysconfdir}/init.d/mqtt-publisher
}

COMPATIBLE_MACHINE = "^rpi$"
