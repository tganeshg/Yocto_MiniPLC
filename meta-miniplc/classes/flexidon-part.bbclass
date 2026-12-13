# A part of FlexiDon iX: installs /usr/share/flexidon/parts/${PN}, read by the About
# screens (web and display) to list the parts with their version and build, and to
# tell whether each one runs (through its pid files).
#
#   FLEXIDON_PART_NAME      what the part is, as the screens show it
#   FLEXIDON_PART_PIDFILES  pid files of its services, space separated (none: not a service)
#   FLEXIDON_PART_ORDER     position in the list (10, 20, ...)

FLEXIDON_PART_NAME ?= "${PN}"
FLEXIDON_PART_PIDFILES ?= ""
FLEXIDON_PART_ORDER ?= "90"

do_install:append() {
    install -d ${D}${datadir}/flexidon/parts
    printf 'name=%s\nversion=%s\nbuild=%s\norder=%s\npidfiles=%s\n' \
        "${FLEXIDON_PART_NAME}" "${FLEXIDON_VERSION}" "${PR}" "${FLEXIDON_PART_ORDER}" "${FLEXIDON_PART_PIDFILES}" \
        > ${D}${datadir}/flexidon/parts/${PN}
    chmod 0644 ${D}${datadir}/flexidon/parts/${PN}
}

FILES:${PN} += "${datadir}/flexidon/parts/${PN}"
