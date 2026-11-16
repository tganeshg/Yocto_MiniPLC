/*
 * api/timezone.js --- device time zone.
 *
 * Backed by the firmware REST server (plc-firmware):
 *   GET  /api/config/timezone        -> { timezone, available }
 *   GET  /api/config/timezone/zones  -> { zones: ["Africa/Abidjan", ...] }
 *   POST /api/config/timezone        { timezone } -> 204
 *
 * The device keeps UTC internally (kernel clock, pool epoch); the zone only
 * changes how local time is shown (HMI clock, logs). `available` is false when
 * the tzdata packages are not installed on the device.
 *
 * Like the other api modules, calls fall back to demo data when the endpoint is
 * unreachable and tag the result `source: "live" | "demo"`.
 */
import { api } from "./client.js";

const PATH = "/config/timezone";
const ZONES_PATH = "/config/timezone/zones";

const DEMO_ZONES = [
  "UTC", "Africa/Cairo", "America/Chicago", "America/New_York", "America/Los_Angeles",
  "Asia/Dubai", "Asia/Kolkata", "Asia/Singapore", "Asia/Tokyo",
  "Australia/Sydney", "Europe/Berlin", "Europe/London",
];

export async function getTimezone() {
  try {
    const d = await api.get(PATH);
    if (d && typeof d.timezone === "string")
      return { timezone: d.timezone, available: d.available !== false, source: "live" };
    throw new Error("unexpected timezone payload");
  } catch {
    return { timezone: "UTC", available: true, source: "demo" };
  }
}

export async function getZones() {
  try {
    const d = await api.get(ZONES_PATH);
    if (d && Array.isArray(d.zones)) return { zones: d.zones.map(String), source: "live" };
    throw new Error("unexpected zones payload");
  } catch {
    return { zones: DEMO_ZONES, source: "demo" };
  }
}

/** Throws ApiError (message carries the server's `{error}`) on rejection. */
export async function setTimezone(name) {
  await api.post(PATH, { timezone: name });
}

/* ---- formatting (browser Intl does the zone maths) ----------------------- */

/** "UTC+05:30" for `tz` at `date`; "" if the browser doesn't know the zone. */
export function zoneOffsetLabel(tz, date = new Date()) {
  try {
    const part = new Intl.DateTimeFormat("en", { timeZone: tz, timeZoneName: "longOffset" })
      .formatToParts(date).find((p) => p.type === "timeZoneName");
    const v = part ? part.value.replace("GMT", "UTC") : "";
    return v === "UTC" ? "UTC+00:00" : v;
  } catch { return ""; }
}

/** { date: "2026-11-15", time: "16:54:07" } wall-clock in `tz`, or null. */
export function fmtInZone(epochSec, tz) {
  try {
    const parts = new Intl.DateTimeFormat("en-GB", {
      timeZone: tz, hourCycle: "h23",
      year: "numeric", month: "2-digit", day: "2-digit",
      hour: "2-digit", minute: "2-digit", second: "2-digit",
    }).formatToParts(new Date(epochSec * 1000));
    const g = (t) => parts.find((p) => p.type === t)?.value ?? "";
    return { date: `${g("year")}-${g("month")}-${g("day")}`, time: `${g("hour")}:${g("minute")}:${g("second")}` };
  } catch { return null; }
}
