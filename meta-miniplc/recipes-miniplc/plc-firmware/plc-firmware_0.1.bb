SUMMARY = "Mini PLC firmware — REST API, tag registry, PLC projects (civetweb)"
PR = "r24"
HOMEPAGE = "https://github.com/"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

FILESEXTRAPATHS:prepend := "${THISDIR}/../plc-firmware-src:${THISDIR}/files:${THISDIR}/../dlms-common:${THISDIR}/../modbus-common:${THISDIR}/../mqtt-common:${THISDIR}/../plc-runtime/files:${THISDIR}/../about-common:${THISDIR}/../net-common:${THISDIR}/../screens-common:"

SRC_URI = " \
    file://CMakeLists.txt \
    file://plc_main.c \
    file://core/paths.h \
    file://core/ntp_watch.c \
    file://core/ntp_watch.h \
    file://core/tag_registry.c \
    file://core/tag_registry.h \
    file://dlms_origin.h \
    file://modbus_config.c \
    file://modbus_config.h \
    file://api/rest_api.c \
    file://api/rest_api.h \
    file://api/rest_tags.c \
    file://api/rest_tags.h \
    file://api/rest_util.h \
    file://api/rest_plc.c \
    file://api/rest_plc.h \
    file://api/rest_net.c \
    file://api/rest_net.h \
    file://api/rest_health.c \
    file://api/rest_health.h \
    file://api/rest_mqtt.c \
    file://api/rest_mqtt.h \
    file://api/rest_about.c \
    file://api/rest_about.h \
    file://api/rest_netcfg.c \
    file://api/rest_netcfg.h \
    file://api/rest_screens.c \
    file://api/rest_screens.h \
    file://flexidon_net.c \
    file://flexidon_net.h \
    file://flexidon_net_cli.c \
    file://flexidon-net-if \
    file://flexidon-network.init \
    file://dhcpcd.enter-hook \
    file://flexidon_about.c \
    file://flexidon_about.h \
    file://mqtt_config.c \
    file://mqtt_config.h \
    file://screens_config.c \
    file://screens_config.h \
    file://plc_shm.c \
    file://plc_shm.h \
    file://plc_image.h \
    file://plc_vm.h \
    file://config/device_config.c \
    file://config/device_config.h \
    file://hmi/hmi_fallback.h \
    file://plc-firmware.service \
    file://plc-firmware.init \
    file://miniplc-tmpfiles.conf \
"

S = "${WORKDIR}"

inherit cmake systemd pkgconfig update-rc.d

COMPATIBLE_MACHINE = "^rpi$"

INITSCRIPT_PACKAGES = "${PN}"
INITSCRIPT_NAME:${PN} = "plc-firmware"
INITSCRIPT_PARAMS:${PN} = "defaults 90 10"
# flexidon-network (network settings) is registered in pkg_postinst below: update-rc.d.bbclass
# takes one script per package.

DEPENDS += "civetweb json-c libmdcu-pool "
RDEPENDS:${PN} += "civetweb json-c libmdcu-pool plc-runtime init-ifupdown dhcpcd iproute2 iw wpa-supplicant "

SYSTEMD_SERVICE:${PN} = "plc-firmware.service"
SYSTEMD_AUTO_ENABLE = "enable"

FILES:${PN} += "${systemd_system_unitdir}/plc-firmware.service ${nonarch_libdir}/tmpfiles.d/miniplc-plc.conf ${sysconfdir}/init.d/plc-firmware ${sysconfdir}/init.d/flexidon-network ${sbindir}/flexidon-net-if ${sysconfdir}/dhcpcd.enter-hook"

do_install:append() {
    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/plc-firmware.service ${D}${systemd_system_unitdir}/plc-firmware.service

    install -d ${D}${nonarch_libdir}/tmpfiles.d
    install -m 0644 ${WORKDIR}/miniplc-tmpfiles.conf ${D}${nonarch_libdir}/tmpfiles.d/miniplc-plc.conf

    install -d ${D}${sysconfdir}/init.d
    install -m 0755 ${WORKDIR}/plc-firmware.init ${D}${sysconfdir}/init.d/plc-firmware

    install -m 0755 ${WORKDIR}/flexidon-network.init ${D}${sysconfdir}/init.d/flexidon-network
    # Ethernet's DNS servers before Wi-Fi's in resolv.conf (see the file)
    install -m 0644 ${WORKDIR}/dhcpcd.enter-hook ${D}${sysconfdir}/dhcpcd.enter-hook
    install -d ${D}${sbindir}
    install -m 0755 ${WORKDIR}/flexidon-net-if ${D}${sbindir}/flexidon-net-if
}

# after networking (S01), as the display's old mdcu-network was
pkg_postinst:${PN}:append() {
    if [ -n "$D" ]; then OPT="-r $D"; else OPT=""; fi
    update-rc.d $OPT -f flexidon-network remove >/dev/null 2>&1 || true
    update-rc.d $OPT flexidon-network start 05 2 3 4 5 . stop 95 0 1 6 . >/dev/null 2>&1 || true
}

# About screens: name and services of this part (classes/flexidon-part.bbclass)
inherit flexidon-part
FLEXIDON_PART_NAME = "Firmware (REST, tags)"
FLEXIDON_PART_PIDFILES = "/run/plc_firmware.pid"
FLEXIDON_PART_ORDER = "10"
