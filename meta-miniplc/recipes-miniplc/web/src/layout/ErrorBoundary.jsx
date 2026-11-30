import { Component } from "react";

/*
 * ErrorBoundary --- without it an error while drawing removes the whole page (white
 * screen). With it the sidebar stays and the error can be reported.
 */
export default class ErrorBoundary extends Component {
  state = { error: null };

  static getDerivedStateFromError(error) {
    return { error };
  }

  render() {
    if (!this.state.error) return this.props.children;
    return (
      <div className="mdcu-card">
        <div className="alert alert-danger mb-3">
          <strong>This page has stopped because of an error.</strong> The device keeps running.
          <div className="font-monospace small mt-2">{String(this.state.error?.message || this.state.error)}</div>
        </div>
        <button type="button" className="btn btn-primary btn-sm" onClick={() => window.location.reload()}>Reload page</button>
      </div>
    );
  }
}
