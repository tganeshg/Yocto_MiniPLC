import { useEffect, useRef } from "react";

/* Dialog --- small modal. Buttons: [{ label, kind, onClick, disabled }]. */
export default function Dialog({ title, children, buttons, onClose, busy }) {
  const first = useRef(null);
  useEffect(() => {
    first.current?.focus();
    const esc = (ev) => ev.key === "Escape" && !busy && onClose();
    window.addEventListener("keydown", esc);
    return () => window.removeEventListener("keydown", esc);
  }, [onClose, busy]);
  return (
    <>
      <div className="modal-backdrop fade show" />
      <div className="modal fade show d-block" tabIndex="-1" role="dialog" aria-modal="true" aria-label={title} onMouseDown={(ev) => ev.target === ev.currentTarget && !busy && onClose()}>
        <div className="modal-dialog modal-dialog-centered">
          <div className="modal-content mdcu-modal" tabIndex={-1} ref={first}>
            <div className="modal-header"><h6 className="modal-title mb-0">{title}</h6><button type="button" className="btn-close" aria-label="Close" disabled={busy} onClick={onClose} /></div>
            <div className="modal-body">{children}</div>
            <div className="modal-footer">
              <button type="button" className="btn btn-outline-secondary btn-sm" disabled={busy} onClick={onClose}>Cancel</button>
              {buttons.map((b) => (
                <button key={b.label} type="button" className={`btn btn-${b.kind || "primary"} btn-sm`} disabled={busy || b.disabled} onClick={b.onClick}>
                  {busy && <span className="spinner-border spinner-border-sm me-1" role="status" />}{b.label}
                </button>
              ))}
            </div>
          </div>
        </div>
      </div>
    </>
  );
}
