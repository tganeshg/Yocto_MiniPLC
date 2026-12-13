import { useState } from "react";
import Sidebar from "./Sidebar.jsx";
import Topbar from "./Topbar.jsx";
import ErrorBoundary from "./ErrorBoundary.jsx";
import NetPendingBanner from "../components/network/NetPendingBanner.jsx";

/*
 * AppShell --- the persistent layout frame (sidebar + topbar + main).
 * Page content is passed as children; the active page supplies its title. A network
 * change waiting to be kept is shown above every page (NetPendingBanner).
 *
 * Responsive: on desktop the sidebar is a fixed grid column; below the `lg`
 * breakpoint it collapses to an off-canvas drawer toggled from the topbar.
 */
export default function AppShell({ title, children }) {
  const [navOpen, setNavOpen] = useState(false);

  return (
    <div className={`mdcu-shell${navOpen ? " nav-open" : ""}`}>
      <Sidebar open={navOpen} onNavigate={() => setNavOpen(false)} />
      <Topbar title={title} onToggleNav={() => setNavOpen((v) => !v)} />
      <main className="mdcu-main"><NetPendingBanner /><ErrorBoundary key={title}>{children}</ErrorBoundary></main>
      <div
        className="mdcu-backdrop"
        onClick={() => setNavOpen(false)}
        aria-hidden="true"
      />
    </div>
  );
}
