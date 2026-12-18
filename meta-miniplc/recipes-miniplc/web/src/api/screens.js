/*
 * api/screens.js --- Screens: the user's own pages on the display (design 05).
 *
 *   GET    /api/screens                     -> { version, pages, saved, fileError?, limits }
 *   POST   /api/screens  { version, pages }  -> the pages as saved; 400 { error } with
 *          "pages[i].objects[k].field: why" when a check fails
 *   GET    /api/screens/pictures            -> { pictures: [{ name, width, height, bytes }],
 *                                               usedBytes, maxBytes, maxTotal }
 *   GET    /api/screens/pictures/<name>     -> the picture file (FXP1, domain/screens.js)
 *   POST   /api/screens/pictures/<name>     the picture file -> { name, width, height, bytes }
 *   DELETE /api/screens/pictures/<name>     409 while a saved page uses it
 */
import { api, ApiError } from "./client.js";

export const getScreens = () => api.get("/screens");
export const saveScreens = (doc) => api.post("/screens", doc, { timeout: 15000 });
export const getPictures = () => api.get("/screens/pictures");

async function raw(method, path, body) {
  const ctrl = new AbortController();
  const timer = setTimeout(() => ctrl.abort(), 30000);
  try {
    const res = await fetch(`/api${path}`, {
      method,
      body,
      headers: body ? { "Content-Type": "application/octet-stream" } : undefined,
      signal: ctrl.signal,
    });
    if (!res.ok) {
      let detail = "";
      try { const j = await res.json(); if (j && j.error) detail = j.error; } catch { /* not JSON */ }
      throw new ApiError(detail || `HTTP ${res.status} on ${path}`, res.status);
    }
    return res;
  } finally {
    clearTimeout(timer);
  }
}

export const uploadPicture = async (name, bytes) => (await raw("POST", `/screens/pictures/${name}`, bytes)).json();
export const deletePicture = (name) => raw("DELETE", `/screens/pictures/${name}`);
export const loadPicture = async (name) => new Uint8Array(await (await raw("GET", `/screens/pictures/${name}`)).arrayBuffer());
