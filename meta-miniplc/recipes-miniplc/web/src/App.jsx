import { lazy, Suspense } from "react";
import { Navigate, Routes, Route } from "react-router-dom";
import AppShell from "./layout/AppShell.jsx";
import Overview from "./pages/Overview.jsx";
import Modbus from "./pages/Modbus.jsx";
import Dlms from "./pages/Dlms.jsx";
import MqttJson from "./pages/MqttJson.jsx";
import MqttSparkplug from "./pages/MqttSparkplug.jsx";
import Status from "./pages/Status.jsx";
import Tags from "./pages/Tags.jsx";
import Settings from "./pages/Settings.jsx";
import About from "./pages/About.jsx";
import Licenses from "./pages/Licenses.jsx";
import Placeholder from "./pages/Placeholder.jsx";
import { NAV_LEAVES } from "./layout/navModel.js";

// The PLC editor is large: loaded only when its page is opened.
const Plc = lazy(() => import("./pages/Plc.jsx"));
const Screens = lazy(() => import("./pages/Screens.jsx"));

// Implemented pages keyed by route --- everything else falls back to the
// roadmap placeholder until its section is built.
const PAGES = {
  "/": <Overview />,
  "/protocols/modbus": <Modbus />,
  "/protocols/dlms": <Dlms />,
  "/iot/mqtt/json": <MqttJson />,
  "/iot/mqtt/sparkplug": <MqttSparkplug />,
  "/status": <Status />,
  "/tags": <Tags />,
  "/plc": <Suspense fallback={<div className="text-secondary small">Loading…</div>}><Plc /></Suspense>,
  "/screens": <Suspense fallback={<div className="text-secondary small">Loading…</div>}><Screens /></Suspense>,
  "/settings": <Settings />,
  "/about": <About />,
};

/*
 * App --- route table generated from navModel.js so every sidebar entry has a
 * matching route. Pages not in PAGES render a roadmap placeholder.
 */
const page = (title, element) => <AppShell title={title}>{element}</AppShell>;

export default function App() {
  return (
    <Routes>
      {NAV_LEAVES.map((item) => (
        <Route
          key={item.to}
          path={item.to}
          element={page(
            item.title || item.label,
            PAGES[item.to] || <Placeholder name={item.label} />
          )}
        />
      ))}
      {/* linked from About, not in the menu */}
      <Route path="/about/licenses" element={page("Open-source licenses", <Licenses />)} />
      {/* the page before JSON and Sparkplug B were split */}
      <Route path="/iot/mqtt" element={<Navigate to="/iot/mqtt/json" replace />} />
      <Route path="*" element={page("Not found", <Placeholder name="Page not found" />)} />
    </Routes>
  );
}
