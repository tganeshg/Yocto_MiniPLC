/*
 * navModel --- single source of truth for the sidebar menu AND the route table.
 * Sidebar.jsx renders this tree (recursively); App.jsx flattens the leaves into
 * <Route>s so the nav and the router can never drift apart.
 *
 * A node is either:
 *   - a leaf  : { to, label, icon, end?, title? }    -> NavLink + Route (title: page
 *               heading when the label alone says too little)
 *   - a group : { label, icon, children: [node...] }  -> collapsible dropdown
 * Groups may nest (Configuration > Industrial Protocols > Factory Automation > Modbus).
 * Group labels must be unique: the sidebar keeps each group's open state by label.
 *
 * Top-level model:
 *   Overview | Configuration | Status | Tags | Settings | About
 *   - Configuration holds the protocol groups, PLC and Screens (everything you set up).
 *   - Status will list only *configured* protocols' live status (empty today).
 *   - Tags = every value on the device, whichever driver it comes from.
 *   - Settings = general system (network / Ethernet-IP, RTC clock, ...).
 *   - About = product model, firmware version, UI version, ...
 */
export const NAV_MENU = [
  { to: "/", label: "Overview", icon: "bi-speedometer2", end: true, ready: true },
  {
    label: "Configuration",
    icon: "bi-sliders2",
    children: [
      {
        label: "Industrial Protocols",
        icon: "bi-hdd-network",
        // grouped by where each protocol is used; the page addresses stay flat
        children: [
          {
            label: "Factory Automation",
            icon: "bi-gear-wide-connected",
            children: [
              { to: "/protocols/modbus", label: "Modbus", icon: "bi-hdd-network" },
              { to: "/protocols/profinet", label: "PROFINET", icon: "bi-ethernet" },
              { to: "/protocols/profibus", label: "PROFIBUS", icon: "bi-hdd-stack" },
              { to: "/protocols/ethercat", label: "EtherCAT", icon: "bi-diagram-2" },
              { to: "/protocols/ethernet-ip", label: "EtherNet/IP", icon: "bi-router" },
            ],
          },
          {
            label: "Energy Metering",
            icon: "bi-speedometer",
            children: [
              { to: "/protocols/dlms", label: "DLMS / COSEM", icon: "bi-lightning-charge" },
              { to: "/protocols/iec102", label: "IEC 60870-5-102", icon: "bi-broadcast" },
            ],
          },
          {
            label: "Power Grid",
            icon: "bi-plug",
            children: [
              { to: "/protocols/iec104", label: "IEC 60870-5-104", icon: "bi-broadcast-pin" },
              { to: "/protocols/iec61850", label: "IEC 61850", icon: "bi-lightning" },
            ],
          },
        ],
      },
      {
        label: "IoT Protocols",
        icon: "bi-cloud",
        children: [
          {
            label: "MQTT",
            icon: "bi-cloud-arrow-up",
            children: [
              { to: "/iot/mqtt/json", label: "JSON", title: "MQTT · JSON", icon: "bi-braces" },
              { to: "/iot/mqtt/sparkplug", label: "Sparkplug B", title: "MQTT · Sparkplug B", icon: "bi-lightning" },
            ],
          },
          { to: "/iot/opcua", label: "OPC UA", icon: "bi-cloud" },
        ],
      },
      { to: "/plc", label: "PLC", icon: "bi-diagram-3" },
      { to: "/screens", label: "Screens", icon: "bi-display" },
    ],
  },
  { to: "/status", label: "Status", icon: "bi-activity" },
  { to: "/tags", label: "Tags", icon: "bi-tags" },
  { to: "/settings", label: "Settings", icon: "bi-gear" },
  { to: "/about", label: "About", icon: "bi-info-circle" },
];

// All routable leaves (groups recursively flattened) --- consumed by the router.
function collectLeaves(nodes) {
  return nodes.flatMap((n) => (n.children ? collectLeaves(n.children) : n));
}
export const NAV_LEAVES = collectLeaves(NAV_MENU);
