import { Routes, Route } from "react-router-dom";
import AppShell from "./layout/AppShell.jsx";
import Overview from "./pages/Overview.jsx";
import Modbus from "./pages/Modbus.jsx";
import Dlms from "./pages/Dlms.jsx";
import Status from "./pages/Status.jsx";
import Settings from "./pages/Settings.jsx";
import Placeholder from "./pages/Placeholder.jsx";
import { NAV_LEAVES } from "./layout/navModel.js";

// Implemented pages keyed by route --- everything else falls back to the
// roadmap placeholder until its section is built.
const PAGES = {
  "/": <Overview />,
  "/protocols/modbus": <Modbus />,
  "/protocols/dlms": <Dlms />,
  "/status": <Status />,
  "/settings": <Settings />,
};

/*
 * App --- route table generated from navModel.js so every sidebar entry has a
 * matching route. Overview is the only implemented page; the rest render a
 * roadmap placeholder and are filled in section by section.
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
            item.label,
            PAGES[item.to] || <Placeholder name={item.label} />
          )}
        />
      ))}
      <Route path="*" element={page("Not found", <Placeholder name="Page not found" />)} />
    </Routes>
  );
}
