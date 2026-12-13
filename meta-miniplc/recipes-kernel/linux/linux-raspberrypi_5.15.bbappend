# Real-time kernel (PREEMPT_RT), needed for a constant PLC scan time.
# Why, and the measurements: Docs/design/02-plc.md section 4.
#
# The patch must match LINUX_VERSION exactly; change both together.
# MINIPLC_RT = "0" in local.conf builds the stock kernel (for comparison).

FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

MINIPLC_RT ?= "1"
MINIPLC_RT_PATCH = "5.15.92-rt57"

SRC_URI:append = "${@bb.utils.contains('MINIPLC_RT', '1', ' \
    https://cdn.kernel.org/pub/linux/kernel/projects/rt/5.15/older/patch-${MINIPLC_RT_PATCH}.patch.xz;name=rt \
    file://0001-usb-dwc_otg-keep-the-FIQ-usable-on-PREEMPT_RT.patch \
    file://0002-dmaengine-do-not-spin-in-dma_sync_wait-on-PREEMPT_RT.patch \
    file://0003-iio-dht11-request-the-interrupt-once-not-threaded.patch \
    file://0004-iio-dht11-read-the-tenths-newer-DHT11-sensors-send.patch \
    file://0005-iio-dht11-read-from-the-falling-edges-when-an-edge-was-lost.patch \
    file://preempt-rt.cfg', '', d)}"
SRC_URI[rt.sha256sum] = "abced24190e8ecc8289aa68bf002e52aecef1f5ef500e870961c71d518592da0"

python () {
    if d.getVar('MINIPLC_RT') == '1':
        patch, kernel = d.getVar('MINIPLC_RT_PATCH'), d.getVar('LINUX_VERSION')
        if patch.split('-')[0] != kernel:
            raise bb.parse.SkipRecipe("real-time patch %s does not match kernel %s" % (patch, kernel))
}
