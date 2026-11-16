/*
 * domain/protocols.js --- which protocols count as "configured".
 *
 * Shared by the Status and Overview pages so they always agree. A protocol is
 * configured once the user has set a connection target or any reads; the
 * firmware returns an empty default document (no host, no reads) until then.
 * A configured-but-disabled protocol still counts (it is shown as "Disabled").
 */

export function isModbusConfigured(cfg) {
  if (!cfg) return false;
  const c = cfg.connection || {};
  const target = c.transport === "rtu" ? c.serialPort : c.ip;
  return (cfg.reads?.length ?? 0) > 0 || !!(c.enabled && target) || !!(c.ip && String(c.ip).trim());
}

export function isDlmsConfigured(cfg) {
  if (!cfg) return false;
  const c = cfg.connection || {};
  return (cfg.reads?.length ?? 0) > 0 || !!(c.ip && String(c.ip).trim());
}
