import { defineConfig } from "vite";
import react from "@vitejs/plugin-react";

// The built assets are served statically by nginx at the device root ("/"),
// and "/api/*" is reverse-proxied to civetweb on :5080 (see miniplc.conf).
//
// For local development against a real device, point VITE_API_TARGET at the
// Pi, e.g.  VITE_API_TARGET=http://10.42.0.252 npm run dev
const API_TARGET = process.env.VITE_API_TARGET || "http://10.42.0.252";

export default defineConfig({
  plugins: [react()],
  // Absolute base: nginx serves the bundle at the device root ("/") with an
  // SPA fallback (try_files ... /index.html). A relative "./" base breaks on
  // nested routes -- refreshing /protocols/modbus would request
  // /protocols/assets/*.js, miss, and fall back to index.html (HTML served as
  // JS -> blank page). Absolute "/assets/*" resolves the same on every route.
  base: "/",
  server: {
    host: true,
    port: 5173,
    proxy: {
      "/api": {
        target: API_TARGET,
        changeOrigin: true,
      },
    },
  },
  build: {
    outDir: "dist",
    emptyOutDir: true,
  },
});
