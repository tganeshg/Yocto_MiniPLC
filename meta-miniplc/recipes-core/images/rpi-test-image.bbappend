# Add MiniHMI product payload + RTL8192CU WiFi dongle firmware to the
# stock rpi-test-image. The packagegroup pulls in plc-firmware,
# miniplc-hmi, mini-plc-web and their runtime deps.

IMAGE_INSTALL:append = " packagegroup-miniplc"
IMAGE_INSTALL:append = " linux-firmware-rtl8192cu"

# /etc/flexidon-release: product version, build time, commit, the parts as built
# (scripts/flexidon-release.sh; read by the About screens). os-release for the OS line.
IMAGE_INSTALL:append = " os-release"
ROOTFS_POSTPROCESS_COMMAND += "flexidon_release; "
flexidon_release () {
    c=$(git -C ${FLEXIDON_LAYERDIR} rev-parse --short HEAD 2>/dev/null || echo unknown)
    git -C ${FLEXIDON_LAYERDIR} diff --quiet HEAD -- . 2>/dev/null || c="$c-modified"
    sh ${FLEXIDON_LAYERDIR}/scripts/flexidon-release.sh ${IMAGE_ROOTFS} ${FLEXIDON_VERSION} "$c"
}
flexidon_release[vardepsexclude] += "DATETIME"
