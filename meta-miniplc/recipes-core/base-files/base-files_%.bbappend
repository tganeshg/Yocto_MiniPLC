# The product's device name, not the board's (poky uses ${MACHINE}: "raspberrypi").
# Same default as the network settings (net-common/flexidon_net.h FXN_HOSTNAME); changed
# on the web (Settings > Network) or the display.
hostname = "flexidon"
PR:append = ".fx1"
