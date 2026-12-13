# Add MiniHMI product payload + RTL8192CU WiFi dongle firmware to the
# stock rpi-test-image. The packagegroup pulls in plc-firmware,
# miniplc-hmi, mini-plc-web and their runtime deps.

IMAGE_INSTALL:append = " packagegroup-miniplc"
IMAGE_INSTALL:append = " linux-firmware-rtl8192cu"

# /etc/flexidon-release: product version, build time, commit, the parts as built
# (scripts/flexidon-release.sh); /etc/flexidon-device: the product as the customer sees
# it (placeholders until set at the factory); /usr/share/flexidon/licenses: every
# component's license texts (scripts/flexidon-licenses.sh). Read by the About screens and
# the open-source licenses page. os-release for Diagnostics.
IMAGE_INSTALL:append = " os-release"
ROOTFS_POSTPROCESS_COMMAND += "flexidon_release; "
flexidon_release () {
    c=$(git -C ${FLEXIDON_LAYERDIR} rev-parse --short HEAD 2>/dev/null || echo unknown)
    git -C ${FLEXIDON_LAYERDIR} diff --quiet HEAD -- . 2>/dev/null || c="$c-modified"
    sh ${FLEXIDON_LAYERDIR}/scripts/flexidon-release.sh ${IMAGE_ROOTFS} ${FLEXIDON_VERSION} "$c"
    install -m 0644 ${FLEXIDON_LAYERDIR}/recipes-miniplc/about-common/flexidon-device ${IMAGE_ROOTFS}${sysconfdir}/flexidon-device
    # license_create_manifest (license_image.bbclass) has run: it is prepended
    sh ${FLEXIDON_LAYERDIR}/scripts/flexidon-licenses.sh ${LICENSE_DIRECTORY}/${IMAGE_NAME}/license.manifest \
        ${LICENSE_DIRECTORY} ${IMAGE_ROOTFS}${datadir}/flexidon/licenses
}
flexidon_release[vardepsexclude] += "DATETIME"
