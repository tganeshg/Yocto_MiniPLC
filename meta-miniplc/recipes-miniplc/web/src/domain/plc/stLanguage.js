/* Structured text for CodeMirror: colours, folding is not needed. */
import { StreamLanguage } from "@codemirror/language";

const KW = new Set(("IF THEN ELSE ELSIF END_IF CASE OF END_CASE FOR TO BY DO END_FOR WHILE END_WHILE REPEAT UNTIL END_REPEAT EXIT RETURN " +
  "AND OR XOR NOT MOD").split(" "));
const ATOM = new Set(["TRUE", "FALSE"]);
const FN = /^(ABS|SQRT|MIN|MAX|LIMIT|SEL|SHL|SHR|SCALE|INRANGE|TRUNC|ADD|SUB|MUL|DIV|MOVE|NEG|EQ|NE|LT|LE|GT|GE|[A-Z]+_TO_[A-Z]+)$/i;
export const KEYWORDS = [...KW, ...ATOM];
export const FUNCTIONS = ["ABS", "SQRT", "MIN", "MAX", "LIMIT", "SEL", "SHL", "SHR", "SCALE", "INRANGE", "TRUNC", "INT_TO_REAL", "REAL_TO_INT",
  "INT_TO_DINT", "DINT_TO_INT", "DINT_TO_REAL", "REAL_TO_DINT", "UINT_TO_INT", "INT_TO_UINT", "BOOL_TO_INT", "INT_TO_BOOL", "TIME_TO_DINT", "DINT_TO_TIME", "LREAL_TO_REAL"];

export const stLanguage = StreamLanguage.define({
  name: "st",
  startState: () => ({ comment: null }),
  token(s, st) {
    if (st.comment) {
      if (s.skipTo(st.comment)) { s.match(st.comment); st.comment = null; } else s.skipToEnd();
      return "comment";
    }
    if (s.eatSpace()) return null;
    if (s.match("//")) { s.skipToEnd(); return "comment"; }
    if (s.match("(*")) { st.comment = "*)"; return "comment"; }
    if (s.match("/*")) { st.comment = "*/"; return "comment"; }
    if (s.match(/^(T|TIME)#[0-9a-z._-]+/i)) return "number";
    if (s.match(/^(16|8|2)#[0-9a-f_]+/i) || s.match(/^\d[\d_]*(\.\d+)?(e[+-]?\d+)?/i)) return "number";
    if (s.match(/^%R\d+(:[A-Z]+)?/i)) return "variableName.special";
    if (s.match(/^[A-Za-z_]\w*/)) {
      const w = s.current().toUpperCase();
      if (KW.has(w)) return "keyword";
      if (ATOM.has(w)) return "atom";
      if (FN.test(w) && s.match(/^\s*\(/, false)) return "function";
      return "variableName";
    }
    if (s.match(/^(:=|=>|<>|<=|>=|\*\*|\.\.)/)) return "operator";
    s.next();
    return null;
  },
  languageData: { commentTokens: { line: "//", block: { open: "(*", close: "*)" } }, closeBrackets: { brackets: ["(", "["] } },
  indent: undefined,
});
