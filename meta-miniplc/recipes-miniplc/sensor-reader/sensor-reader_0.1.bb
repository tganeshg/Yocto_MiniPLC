SUMMARY = "FlexiDon iX sensor reader (standalone process)"
DESCRIPTION = "Reads the DHT11 temperature and humidity sensor on the board through \
the kernel's dht11 driver and stores the values as the tags io.temp1 and io.rh1 \
in the shared register pool."
PR = "r1"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# driver_main (supervisor + worker) is shared with the other drivers.
FILESEXTRAPATHS:prepend := "${THISDIR}/../driver-common:"

SRC_URI = "file://CMakeLists.txt \
           file://sensor_reader_main.c \
           file://driver_main.c \
           file://driver_main.h \
           file://sensor-reader.init \
           "

S = "${WORKDIR}"

inherit cmake pkgconfig update-rc.d

DEPENDS += "libmdcu-pool"
RDEPENDS:${PN} += "libmdcu-pool"
# The kernel reads the sensor (overlay dht11, FLEXIDON_DHT11_GPIO in layer.conf).
RRECOMMENDS:${PN} += "kernel-module-dht11"

INITSCRIPT_PACKAGES = "${PN}"
INITSCRIPT_NAME:${PN} = "sensor-reader"
INITSCRIPT_PARAMS:${PN} = "defaults 92 08"

FILES:${PN} += "${sysconfdir}/init.d/sensor-reader"

do_install:append() {
    install -d ${D}${sysconfdir}/init.d
    install -m 0755 ${WORKDIR}/sensor-reader.init ${D}${sysconfdir}/init.d/sensor-reader
}

COMPATIBLE_MACHINE = "^rpi$"

# About screens: name and services of this part (classes/flexidon-part.bbclass)
inherit flexidon-part
FLEXIDON_PART_NAME = "Sensor reader"
FLEXIDON_PART_PIDFILES = "/run/sensor-reader.pid"
FLEXIDON_PART_ORDER = "65"
