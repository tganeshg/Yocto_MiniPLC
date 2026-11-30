import { useEffect, useRef } from "react";
import { Annotation, EditorState, Compartment, StateEffect, StateField } from "@codemirror/state";
import { EditorView, keymap, lineNumbers, highlightActiveLine, drawSelection, Decoration, WidgetType } from "@codemirror/view";
import { defaultKeymap, history, historyKeymap, indentWithTab, toggleComment } from "@codemirror/commands";
import { HighlightStyle, syntaxHighlighting, bracketMatching, indentUnit } from "@codemirror/language";
import { setDiagnostics, lintGutter } from "@codemirror/lint";
import { autocompletion, completionKeymap, closeBrackets } from "@codemirror/autocomplete";
import { tags as t } from "@lezer/highlight";
import { stLanguage, KEYWORDS, FUNCTIONS } from "../../domain/plc/stLanguage.js";
import { liveText } from "../../domain/plc/names.js";

/*
 * StEditor --- structured text editor. Errors come from the device's compiler; live
 * values are shown at the end of the lines that use them.
 */

const theme = EditorView.theme({
  "&": { height: "100%", fontSize: "13px", backgroundColor: "var(--mdcu-surface)", color: "var(--mdcu-text)" },
  ".cm-scroller": { fontFamily: "var(--bs-font-monospace)", lineHeight: "1.55" },
  ".cm-gutters": { backgroundColor: "var(--mdcu-surface-2)", color: "var(--mdcu-text-muted)", border: "none" },
  ".cm-activeLine": { backgroundColor: "color-mix(in srgb, var(--mdcu-primary) 7%, transparent)" },
  ".cm-activeLineGutter": { backgroundColor: "transparent" },
  ".cm-cursor": { borderLeftColor: "var(--mdcu-text)" },
  "&.cm-focused": { outline: "none" },
  "&.cm-focused .cm-selectionBackground, .cm-selectionBackground": { backgroundColor: "color-mix(in srgb, var(--mdcu-primary) 28%, transparent) !important" },
  ".cm-tooltip": { backgroundColor: "var(--mdcu-surface)", border: "1px solid var(--mdcu-border)", color: "var(--mdcu-text)" },
  ".cm-tooltip-autocomplete ul li[aria-selected]": { backgroundColor: "var(--mdcu-primary)", color: "#fff" },
  ".cm-live": { marginLeft: "2em", padding: "0 .5em", borderRadius: "4px", fontSize: "11px", color: "var(--mdcu-accent)",
    backgroundColor: "color-mix(in srgb, var(--mdcu-accent) 12%, transparent)" },
});
const colours = HighlightStyle.define([
  { tag: t.keyword, color: "var(--mdcu-primary)", fontWeight: "600" },
  { tag: t.atom, color: "var(--mdcu-primary)" },
  { tag: t.number, color: "var(--mdcu-warning)" },
  { tag: t.comment, color: "var(--mdcu-text-muted)", fontStyle: "italic" },
  { tag: t.special(t.variableName), color: "var(--mdcu-danger)" },
  { tag: t.function(t.variableName), color: "var(--mdcu-accent)" },
]);

class Live extends WidgetType {
  constructor(text) { super(); this.text = text; }
  eq(o) { return o.text === this.text; }
  toDOM() {
    const s = document.createElement("span");
    s.className = "cm-live";
    s.textContent = this.text;
    return s;
  }
}
/* marks changes that come from outside, so that they are not reported as edits */
const external = Annotation.define();
const setLive = StateEffect.define();
const liveField = StateField.define({
  create: () => Decoration.none,
  update(d, tr) {
    for (const e of tr.effects) if (e.is(setLive)) return e.value;
    return d.map(tr.changes);
  },
  provide: (f) => EditorView.decorations.from(f),
});

function complete(namesRef) {
  return (ctx) => {
    const w = ctx.matchBefore(/[\w.%]*/);
    if (!w || (w.from === w.to && !ctx.explicit)) return null;
    return {
      from: w.from,
      validFor: /^[\w.]*$/,
      options: [
        ...namesRef.current.map((n) => ({ label: n.name, detail: n.detail, type: n.group === "Variables" ? "variable" : "property", boost: n.group === "Variables" ? 2 : 1 })),
        ...FUNCTIONS.map((f) => ({ label: f, type: "function", apply: `${f}(` })),
        ...KEYWORDS.map((k) => ({ label: k, type: "keyword" })),
      ],
    };
  };
}

export default function StEditor({ source, onChange, readOnly, diags, names, live, goto }) {
  const host = useRef(null);
  const view = useRef(null);
  const ro = useRef(new Compartment());
  const namesRef = useRef(names);
  const changeRef = useRef(onChange);
  namesRef.current = names;
  changeRef.current = onChange;

  useEffect(() => {
    view.current = new EditorView({
      parent: host.current,
      state: EditorState.create({
        doc: source,
        extensions: [
          lineNumbers(), history(), drawSelection(), highlightActiveLine(), bracketMatching(), closeBrackets(), lintGutter(),
          stLanguage, syntaxHighlighting(colours), theme, indentUnit.of("  "), liveField,
          autocompletion({ override: [complete(namesRef)] }),
          keymap.of([{ key: "Mod-/", run: toggleComment }, indentWithTab, ...completionKeymap, ...defaultKeymap, ...historyKeymap]),
          ro.current.of(EditorState.readOnly.of(!!readOnly)),
          EditorView.updateListener.of((u) => { if (u.docChanged && !u.transactions.some((x) => x.annotation(external))) changeRef.current?.(u.state.doc.toString()); }),
          EditorView.contentAttributes.of({ "aria-label": "Structured text" }),
        ],
      }),
    });
    return () => view.current.destroy();
    // the component is keyed by program: one editor per program
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  useEffect(() => { view.current.dispatch({ effects: ro.current.reconfigure(EditorState.readOnly.of(!!readOnly)) }); }, [readOnly]);

  /* undo of the project, or another version loaded */
  useEffect(() => {
    const v = view.current;
    const cur = v.state.doc.toString();
    if (cur !== source) v.dispatch({ changes: { from: 0, to: cur.length, insert: source }, annotations: external.of(true) });
  }, [source]);

  useEffect(() => {
    const v = view.current, doc = v.state.doc;
    const list = (diags || []).filter((d) => d.line >= 1 && d.line <= doc.lines).map((d) => {
      const l = doc.line(d.line);
      const from = Math.min(l.from + Math.max(0, (d.col || 1) - 1), l.to);
      const word = /^[\w.%]+/.exec(doc.sliceString(from, l.to));
      return { from, to: Math.max(from, Math.min(l.to, from + (word ? word[0].length : 1))), severity: d.sev === "error" ? "error" : "warning", message: d.msg };
    });
    v.dispatch(setDiagnostics(v.state, list));
  }, [diags]);

  useEffect(() => {
    const v = view.current, doc = v.state.doc;
    if (!live) { v.dispatch({ effects: setLive.of(Decoration.none) }); return; }
    const marks = [];
    for (let n = 1; n <= doc.lines && n <= 600; n++) {
      const l = doc.line(n);
      const code = l.text.replace(/\/\/.*$/, "").replace(/\(\*.*?\*\)/g, "");
      const seen = [], parts = [];
      for (const m of code.matchAll(/%R\d+(?::[A-Za-z]+)?|[A-Za-z_][\w]*(?:\.[A-Za-z_]\w*)*(?:\[\d+\])?/g)) {
        const k = m[0].toLowerCase();
        if (seen.includes(k) || parts.length >= 6) continue;
        seen.push(k);
        const x = live(k);
        if (x) parts.push(`${m[0]} = ${liveText(x.v, x.type)}`);
      }
      if (parts.length) marks.push(Decoration.widget({ widget: new Live(parts.join("   ")), side: 1 }).range(l.to));
    }
    v.dispatch({ effects: setLive.of(Decoration.set(marks)) });
  }, [live]);

  useEffect(() => {
    if (!goto?.line) return;
    const v = view.current;
    if (goto.line > v.state.doc.lines) return;
    const l = v.state.doc.line(goto.line);
    v.dispatch({ selection: { anchor: Math.min(l.from + Math.max(0, (goto.col || 1) - 1), l.to) }, scrollIntoView: true });
    v.focus();
  }, [goto]);

  return <div className="plc-st" ref={host} />;
}
