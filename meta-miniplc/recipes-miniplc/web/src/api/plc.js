/*
 * api/plc.js --- PLC projects, see plc-firmware-src/api/rest_plc.c for the contract.
 * Checking and testing run on the device, with the same code that later executes the
 * program, so there is no demo fallback here.
 */
import { api } from "./client.js";

const SLOW = { timeout: 60000 };

export const getProject = () => api.get("/plc/project");
export const saveProject = (rev, project) => api.post("/plc/project", { rev, project }, SLOW);
export const checkProject = (project) => api.post("/plc/check", { project }, SLOW);
export const testProject = (project) => api.post("/plc/test", { project }, SLOW);
export const applyProject = (rev, force, comment) => api.post("/plc/apply", { rev, force, comment }, SLOW);
export const getApplied = () => api.get("/plc/applied", SLOW);
export const getVersions = () => api.get("/plc/versions", SLOW);
export const rollback = (version) => api.post("/plc/rollback", { version }, SLOW);
export const getStatus = () => api.get("/plc/status");
export const command = (cmd) => api.post(`/plc/${cmd}`, {}, { timeout: 15000 });
export const getOnline = (hash, i, f) => api.post("/plc/online", { hash, i, f });
export const sim = (body) => api.post("/plc/sim", body, SLOW);

/** "HTTP 409 on /plc/x: message" -> "message" */
export const errorText = (e) => String(e?.message || e || "failed").replace(/^HTTP \d+ on \S+: /, "");
