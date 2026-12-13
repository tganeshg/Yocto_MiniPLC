/*
 * domain/network.js --- wording and small rules of the network settings, the same words
 * as the display (menu.c network screens). No React here. The device checks everything
 * again and answers with a sentence.
 */

export const IPV4 = /^(25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)(\.(25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)){3}$/;

export const COUNTRIES = [
  ["IN", "India"], ["AE", "United Arab Emirates"], ["AU", "Australia"], ["CN", "China"], ["DE", "Germany"],
  ["FR", "France"], ["GB", "United Kingdom"], ["JP", "Japan"], ["SA", "Saudi Arabia"], ["SG", "Singapore"],
  ["US", "United States"],
];

/** Editable copy of an address block. */
export function ipDraft(ip = {}) {
  const dns = ip.dns || [];
  return { mode: ip.mode || "dhcp", address: ip.address || "", netmask: ip.netmask || "255.255.255.0",
           gateway: ip.gateway || "", dns1: dns[0] || "", dns2: dns[1] || "" };
}

/** The block as the device takes it. */
export function ipPayload(d) {
  if (d.mode === "dhcp") return { mode: "dhcp" };
  return { mode: "static", address: d.address.trim(), netmask: d.netmask.trim(), gateway: d.gateway.trim(),
           dns: [d.dns1.trim(), d.dns2.trim()].filter(Boolean) };
}

/** First problem the page can see by itself, or "". */
export function ipProblem(d, who) {
  if (d.mode === "dhcp") return "";
  if (!IPV4.test(d.address.trim())) return `${who}: enter an IP address such as 192.168.1.50.`;
  if (!IPV4.test(d.netmask.trim())) return `${who}: enter a subnet mask such as 255.255.255.0.`;
  for (const [v, w] of [[d.gateway, "gateway"], [d.dns1, "DNS server 1"], [d.dns2, "DNS server 2"]])
    if (v.trim() && !IPV4.test(v.trim())) return `${who}: the ${w} is not an IP address.`;
  return "";
}

/** dBm -> 0..4 bars */
export function bars(dbm) {
  if (dbm == null) return 0;
  return dbm >= -55 ? 4 : dbm >= -65 ? 3 : dbm >= -75 ? 2 : dbm >= -85 ? 1 : 0;
}

export const SECURITY = { open: "open", wep: "WEP (not supported)", wpa: "WPA", wpa2: "WPA2", wpa3: "WPA3 (not supported)" };
/** Networks the device can join. */
export const joinable = (n) => ["open", "wpa", "wpa2"].includes(n.security);

/** Wi-Fi state in words and a colour. */
export function wifiState(s) {
  const w = s?.wifi;
  if (!w) return { text: "–", tone: "secondary" };
  if (!w.present) return { text: "no Wi-Fi adapter", tone: "warning" };
  if (w.state === "connected") return { text: `connected to ${w.ssid}`, tone: "success" };
  if (w.state === "connecting") return { text: "connecting…", tone: "warning" };
  if (w.state === "hotspot") return { text: `hotspot on, ${w.clients} device${w.clients === 1 ? "" : "s"}`, tone: "success" };
  if (w.state === "starting") return { text: "hotspot starting…", tone: "warning" };
  return { text: "off", tone: "secondary" };
}

/** Ethernet state from GET /api/system/network. */
export function ethState(iface) {
  if (!iface) return { text: "–", tone: "secondary" };
  if (iface.carrier === false || iface.state === "down") return { text: "no cable", tone: "danger" };
  const a = iface.ipv4?.[0]?.address;
  if (!a) return { text: "no address yet", tone: "warning" };
  return { text: `connected${iface.speedMbit ? `, ${iface.speedMbit} Mbit/s` : ""}`, tone: "success" };
}

/**
 * Will this page lose the device? host: the address in the browser; ifaces: GET
 * /api/system/network interfaces; which: "eth0" or "wlan0"; next: the address block
 * (ipPayload) or { hotspot: true } / { off: true }; wasDhcp: it is automatic now.
 * Returns null (no), { address } (open that), or { unknown: true } (look on the display).
 */
export function moves(host, ifaces, which, next, wasDhcp) {
  const cur = ifaces?.find((i) => i.name === which)?.ipv4?.[0]?.address;
  if (!cur || cur !== host) return null;
  if (next.off) return { unknown: true };
  if (next.hotspot) return { address: "192.168.50.1" };
  if (next.mode === "dhcp") return wasDhcp ? null : { unknown: true };   /* DHCP gives the same one back */
  return next.address === cur ? null : { address: next.address };
}

/** window event after Keep or Undo: settings on screen are stale */
export const NET_CHANGED = "flexidon-net-changed";

/** "0:47" */
export const mmss = (s) => `${Math.floor(s / 60)}:${String(Math.max(0, s) % 60).padStart(2, "0")}`;
