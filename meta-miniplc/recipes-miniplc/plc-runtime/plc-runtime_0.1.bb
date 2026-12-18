SUMMARY = "FlexiDon iX PLC runtime and compiler"
DESCRIPTION = "plc-runtime executes the applied PLC program at a constant cycle time \
in a real-time process of its own. plc-compiler checks, builds, tests and simulates \
projects for plc-firmware. Design: Docs/design/02-plc.md"
PR = "r2"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

SRC_URI = "file://CMakeLists.txt \
           file://plc_vm.c \
           file://plc_vm.h \
           file://plc_image.c \
           file://plc_image.h \
           file://plc_exec.c \
           file://plc_exec.h \
           file://plc_compile.c \
           file://plc_compile.h \
           file://plc_sim.c \
           file://plc_sim.h \
           file://plc_compiler_main.c \
           file://plc_runtime.h \
           file://plc_runtime_main.c \
           file://plc_scan.c \
           file://plc_exchange.c \
           file://plc_control.c \
           file://plc_shm.c \
           file://plc_shm.h \
           file://plc_io.h \
           file://plc_io_gpiod.c \
           file://plc-runtime.init \
           "

S = "${WORKDIR}"

inherit cmake pkgconfig update-rc.d

DEPENDS += "libmdcu-pool json-c libgpiod"
RDEPENDS:${PN} += "libmdcu-pool json-c libgpiod"

INITSCRIPT_PACKAGES = "${PN}"
INITSCRIPT_NAME:${PN} = "plc-runtime"
# Before the HMI and the drivers, after plc-firmware has published the tags.
INITSCRIPT_PARAMS:${PN} = "defaults 91 09"

FILES:${PN} += "${sysconfdir}/init.d/plc-runtime"

do_install:append() {
    install -d ${D}${sysconfdir}/init.d
    install -m 0755 ${WORKDIR}/plc-runtime.init ${D}${sysconfdir}/init.d/plc-runtime
}

COMPATIBLE_MACHINE = "^rpi$"

# About screens: name and services of this part (classes/flexidon-part.bbclass)
inherit flexidon-part
FLEXIDON_PART_NAME = "PLC runtime"
FLEXIDON_PART_PIDFILES = "/run/plc-runtime.pid"
FLEXIDON_PART_ORDER = "20"
