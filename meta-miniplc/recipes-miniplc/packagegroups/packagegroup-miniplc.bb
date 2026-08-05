SUMMARY = "Mini PLC product meta-package"
DESCRIPTION = "Mini PLC — firmware, web UI (nginx), and runtime dependencies"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

PACKAGE_ARCH = "${MACHINE_ARCH}"

inherit packagegroup

COMPATIBLE_MACHINE = "^rpi$"

RDEPENDS:${PN} = "\
    libmdcu-pool \
    plc-firmware \
    miniplc-hmi \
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
"
