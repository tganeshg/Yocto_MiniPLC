// node tests/web/tags_domain_test.mjs : checks web/src/domain/tags.js (no device).
import assert from "node:assert";
import * as T from "../../recipes-miniplc/web/src/domain/tags.js";

const t = (o) => ({ id: "m.x", type: "u32", scale: 1, offset: 0, value: 5, raw: 5, quality: "good", ageMs: 0, ...o });
assert.equal(T.valueText(undefined), "—");
assert.equal(T.valueText(t({ value: null, raw: null })), "—");
assert.equal(T.valueText(t({ type: "bool", value: false, raw: false })), "OFF");
assert.equal(T.valueText(t({ type: "string", value: "a\"b", raw: "a\"b" })), '"a\\"b"');
assert.equal(T.valueText(t({ type: "u64", value: 18446744073709552000, raw: "18446744073709551615" })), "18446744073709551615");
assert.notEqual(T.valueText(t({ type: "u64", scale: 0.5, value: 4, raw: "8" })), "8");
assert.equal(T.valueText(t({ type: "f32", value: null, raw: null })), "—");
assert.equal(T.valueText(t({ value: [1, 2, 3, 4, 5], raw: [1, 2, 3, 4, 5] })), "[1, 2, 3, 4, …]");
assert.equal(T.valueText(t({ type: "f32", value: [1.5, null], raw: [1.5, null] })), "[1.5, —]");
assert.equal(T.qualityBadge(t({})).text, "good");
assert.equal(T.qualityBadge(t({ quality: "stale", ageMs: 65000 })).hint, "No new value for 1 min");
assert.match(T.qualityBadge(t({ quality: "bad", reason: "no-connection", ageMs: null })).hint, /no connection.*none/);
assert.equal(T.enumText(t({ raw: 1, value: 1 }), "0:Off;1:Run"), "1 (Run)");
assert.equal(T.enumText(t({ type: "bool", raw: true, value: true }), "0:Off;1:Run"), "Run");
assert.equal(T.enumText(t({ raw: 9, value: 9 }), "0:Off;1:Run"), "9");
assert.equal(T.slug("Voltage L1 (V)"), "voltage_l1_v");
assert.ok(T.deviceNameOk("meter1") && !T.deviceNameOk("sys") && !T.deviceNameOk("1a") && !T.deviceNameOk("a".repeat(21)) && !T.deviceNameOk(undefined));

const tags = [
  { id: "a", source: "dlms", address: 6100, type: "u32" }, { id: "b", source: "dlms", address: 6100, type: "u32" },
  { id: "c", source: "modbus", address: 6100, type: "u32" }, { id: "d", source: "dlms", address: 6200, type: "f32" },
];
const r = (id, poolAddress, dataType, enabled = true) => ({ id, poolAddress, dataType, enabled });
let m = T.tagsOfReadings([r(1, 6100, "uint32"), r(2, 6100, "uint32", false), r(3, 6100, "uint32"), r(4, 6200, "float32"), r(5, 6300, "uint16")], tags, "dlms");
assert.deepEqual(Object.fromEntries(Object.entries(m).map(([k, v]) => [k, v.id])), { 1: "a", 3: "b", 4: "d" });
assert.deepEqual(T.tagsOfReadings(null, null, "dlms"), {});
console.log("ALL PASS");
