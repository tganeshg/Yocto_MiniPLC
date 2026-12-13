SUMMARY = "Mini PLC product meta-package"
DESCRIPTION = "Mini PLC — firmware, web UI (nginx), and runtime dependencies"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

PACKAGE_ARCH = "${MACHINE_ARCH}"

inherit packagegroup

# Time zone database for the Settings > Time Zone selector. Every region, but
# not tzdata-posix / tzdata-right (duplicate trees for POSIX / leap-second
# modes that nothing here uses); the full set is ~2.4 MB on disk.
MINIPLC_TZDATA = "tzdata-core tzdata-misc tzdata-africa tzdata-americas \
    tzdata-antarctica tzdata-arctic tzdata-asia tzdata-atlantic \
    tzdata-australia tzdata-europe tzdata-pacific"

COMPATIBLE_MACHINE = "^rpi$"

RDEPENDS:${PN} = "\
    libmdcu-pool \
    plc-firmware \
    plc-runtime \
    miniplc-hmi \
    dlms-poller \
    modbus-poller \
    sensor-reader \
    mqtt-publisher \
    mini-plc-web \
    nginx \
    unzip \
    libgpiod \
    libgpiod-tools \
    netbase \
    init-ifupdown \
    dhcpcd \
    iproute2 \
    chrony \
    chronyc \
    ${MINIPLC_TZDATA} \
"
