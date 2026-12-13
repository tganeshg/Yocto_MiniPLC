SUMMARY = "FlexiDon iX MQTT publisher (standalone process)"
DESCRIPTION = "Publishes tags and registers from the shared pool to an MQTT \
broker as JSON, periodically or on bit and range triggers (design 03), and as a \
Sparkplug B edge node (design 04): two services, each with its own broker. The only binary that links libmosquitto; screens read its status from the pool."
PR = "r10"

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
           file://sparkplug-publisher.init \
           "

S = "${WORKDIR}"

inherit cmake pkgconfig update-rc.d

# libmosquitto is EPL-2.0 / EDL-1.0 (permissive); the package is libmosquitto1.
DEPENDS += "libmdcu-pool json-c mosquitto openssl"
RDEPENDS:${PN} += "libmdcu-pool json-c libmosquitto1 ca-certificates"

# update-rc.d handles one init script per package: the Sparkplug service has its own.
PACKAGES =+ "${PN}-sparkplug"
SUMMARY:${PN}-sparkplug = "FlexiDon iX Sparkplug B publisher service"
RDEPENDS:${PN} += "${PN}-sparkplug"
# not RDEPENDS back on ${PN}: the script checks that the binary is there

INITSCRIPT_PACKAGES = "${PN} ${PN}-sparkplug"
INITSCRIPT_NAME:${PN} = "mqtt-publisher"
INITSCRIPT_PARAMS:${PN} = "defaults 93 07"
INITSCRIPT_NAME:${PN}-sparkplug = "sparkplug-publisher"
INITSCRIPT_PARAMS:${PN}-sparkplug = "defaults 94 06"

FILES:${PN} += "${sysconfdir}/init.d/mqtt-publisher"
FILES:${PN}-sparkplug = "${sysconfdir}/init.d/sparkplug-publisher"

do_install:append() {
    install -d ${D}${sysconfdir}/init.d
    install -m 0755 ${WORKDIR}/mqtt-publisher.init ${D}${sysconfdir}/init.d/mqtt-publisher
    install -m 0755 ${WORKDIR}/sparkplug-publisher.init ${D}${sysconfdir}/init.d/sparkplug-publisher
}

COMPATIBLE_MACHINE = "^rpi$"

# About screens: name and services of this part (classes/flexidon-part.bbclass)
inherit flexidon-part
FLEXIDON_PART_NAME = "MQTT JSON / Sparkplug B"
FLEXIDON_PART_PIDFILES = "/run/mqtt-publisher.pid /run/sparkplug-publisher.pid"
FLEXIDON_PART_ORDER = "50"
