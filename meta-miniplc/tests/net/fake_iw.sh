#!/bin/sh
# A made-up iw for tests on the PC: two networks in reach, one hotspot client.
# FAKE_IW_LINK=0 makes the network not connected.
case "$*" in
"dev wlan0 scan")
cat <<'S'
BSS 11:22:33:44:55:66(on wlan0)
	freq: 2437
	signal: -48.00 dBm
	SSID: Plant-WiFi
	capability: ESS Privacy ShortSlotTime (0x0411)
	RSN:	 * Version: 1
		 * Group cipher: CCMP
		 * Pairwise ciphers: CCMP
		 * Authentication suites: PSK
BSS 22:33:44:55:66:77(on wlan0)
	freq: 2412
	signal: -71.00 dBm
	SSID: Office\x20Guest
	capability: ESS ShortSlotTime (0x0401)
BSS 33:44:55:66:77:88(on wlan0)
	freq: 2462
	signal: -80.00 dBm
	SSID: Plant-WiFi
	capability: ESS Privacy (0x0411)
	RSN:	 * Version: 1
		 * Authentication suites: PSK
BSS 44:55:66:77:88:99(on wlan0)
	freq: 2462
	signal: -66.00 dBm
	SSID: New-WPA3
	capability: ESS Privacy (0x0411)
	RSN:	 * Version: 1
		 * Authentication suites: SAE
S
;;
"dev wlan0 link")
if [ "${FAKE_IW_LINK:-1}" = 1 ]; then printf 'Connected to 11:22:33:44:55:66 (on wlan0)\n\tSSID: Plant-WiFi\n\tfreq: 2437\n\tsignal: -52 dBm\n'
else echo "Not connected."; fi ;;
"dev wlan0 info") printf 'Interface wlan0\n\ttype AP\n\tssid FlexiDon-1ACF\n' ;;
"dev wlan0 station dump") printf 'Station aa:bb:cc:dd:ee:01 (on wlan0)\n\tsignal: -40 dBm\n' ;;
*) exit 1 ;;
esac
