SUMMARY = "FlexiDon iX MQTT publisher (standalone process)"
DESCRIPTION = "Publishes tags and registers from the shared pool to an MQTT \
broker as JSON, periodically or on bit and range triggers (design 03). The \
only binary that links libmosquitto; screens read its status from the pool."
PR = "r0"

LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

SRC_URI = "file://CMakeLists.txt \
           file://mqtt_publisher_main.c \
           "

S = "${WORKDIR}"

inherit cmake pkgconfig

# libmosquitto is EPL-2.0 / EDL-1.0 (permissive); the package is libmosquitto1.
DEPENDS += "mosquitto"
RDEPENDS:${PN} += "libmosquitto1"

COMPATIBLE_MACHINE = "^rpi$"
