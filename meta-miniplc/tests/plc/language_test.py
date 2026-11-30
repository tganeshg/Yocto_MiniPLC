#!/usr/bin/env python3
"""
PLC language test: runs plc-compiler (path in PLCC) on small projects and checks
values, error messages and robustness. Started by run_host_test.sh.
"""
import json
import os
import random
import subprocess
import sys

PLCC = os.environ["PLCC"]
TAGS = [
    {"id": "meter1.p_imp", "type": "u32", "scale": 1, "offset": 0, "address": 6100, "words": 2, "source": "dlms"},
    {"id": "meter1.u_l1", "type": "u16", "scale": 0.1, "offset": 0, "address": 6102, "words": 1, "source": "dlms"},
    {"id": "modbus1.temp", "type": "f32", "scale": 1, "offset": 0, "address": 6200, "words": 2, "source": "modbus"},
    {"id": "modbus1.name", "type": "string", "scale": 1, "offset": 0, "address": 6210, "words": 4, "source": "modbus"},
    {"id": "io.di1", "type": "bool", "scale": 1, "offset": 0, "address": 5000, "words": 1, "source": "io"},
]
fails = total = 0


def check(name, ok, detail=""):
    global fails, total
    total += 1
    if not ok:
        fails += 1
        print(f"  FAIL  {name}   [{detail}]")


def run(project, mode="test"):
    p = subprocess.run([PLCC, mode], input=json.dumps({"project": project, "tags": TAGS}), text=True,
                       capture_output=True, timeout=60)
    if p.returncode != 0 or p.stderr:
        check("plc-compiler runs cleanly", False, f"exit {p.returncode}: {p.stderr[:600]} {json.dumps(project)[:1500] if os.environ.get('SHOW') else ''}")
        return {"ok": False, "diags": [], "tests": []}
    return json.loads(p.stdout)


def st(src, vars=(), globals=(), tests=(), **kw):
    return {"cycleMs": 10, "globals": list(globals), "tests": list(tests), **kw,
            "programs": [{"name": "P_ST", "lang": "ST", "vars": list(vars), "source": src}]}


def V(name, type, init=None, kind="local", **kw):
    v = {"name": name, "type": type, "kind": kind, **kw}
    if init is not None:
        v["init"] = init
    return v


def errors(r):
    return [d for d in r["diags"] if d["sev"] == "error"]


def value(name, src, expect, vars=(), setup=None, scans=1, globals=(), **kw):
    """Run src, then compare."""
    step = {"scans": scans, "expect": {(k if "." in k or "%" in k else "P_ST." + k): v for k, v in expect.items()}}
    if setup:
        step["set"] = setup
    r = run(st(src, vars, globals, [{"name": name, "steps": [step]}], **kw))
    if errors(r):
        check(name, False, errors(r)[0]["msg"])
    else:
        check(name, r["testsOk"], r["tests"][0].get("msg", ""))


def error(name, src, text, vars=(), line=None, **kw):
    r = run(st(src, vars, **kw))
    e = errors(r)
    check(name, any(text in d["msg"] for d in e), [d["msg"] for d in e] or "no error")
    if line and e:
        check(name + " (line)", e[0]["line"] == line, e[0])


def warning(name, src, text, vars=(), **kw):
    r = run(st(src, vars, **kw))
    w = [d["msg"] for d in r["diags"] if d["sev"] == "warning"]
    check(name, any(text in m for m in w) and not errors(r), w or [d["msg"] for d in errors(r)])


N = [V("i", "INT"), V("j", "INT"), V("d", "DINT"), V("u", "UINT"), V("ud", "UDINT"), V("l", "LINT"),
     V("r", "REAL"), V("lr", "LREAL"), V("b", "BOOL"), V("b2", "BOOL"), V("t", "TIME")]


def arithmetic():
    value("precedence", "i := 2 + 3 * 4 - 10 / 5;", {"i": 12}, N)
    value("parentheses", "i := (2 + 3) * -4;", {"i": -20}, N)
    value("integer division truncates", "i := 7 / 2; j := -7 / 2;", {"i": 3, "j": -3}, N)
    value("division of variables", "i := 7; j := i / -2; d := i MOD 4;", {"j": -3, "d": 3}, N)
    value("INT wraps", "i := 32767; i := i + 1;", {"i": -32768}, N)
    value("UINT wraps", "u := 0; u := u - 1;", {"u": 65535}, N)
    value("UINT minus result", "u := 5; i := 10; d := u - i;", {"d": -5}, N)
    value("DINT wraps", "d := 2147483647; d := d + 1;", {"d": -2147483648}, N)
    value("UDINT", "ud := 4294967295; ud := ud + 1;", {"ud": 0}, N)
    value("LINT", "l := 4000000000 * 2;", {"l": 8000000000}, N)
    value("INT times INT in DINT stays INT", "i := 1000; d := i * 1000;", {"d": 16960}, N)
    value("widened first", "i := 1000; d := INT_TO_DINT(i) * 1000;", {"d": 1000000}, N)
    value("real", "r := 10.0 / 4.0; lr := 1.0 / 3.0;", {"r": 2.5, "lr": 1 / 3}, N)
    value("int in real", "i := 7; r := i / 2.0;", {"r": 3.5}, N)
    value("real from int", "i := 7; r := i; lr := i;", {"r": 7, "lr": 7}, N)
    value("real rounds to 32 bit", "r := 0.1; lr := r;", {"lr": {"min": 0.1000000014, "max": 0.1000000016}}, N)
    value("exponent literal", "r := 1.5e3;", {"r": 1500}, N)
    value("hex, binary, underscore", "i := 16#FF; j := 2#1010; d := 1_000_000;", {"i": 255, "j": 10, "d": 1000000}, N)
    value("typed literal", "i := INT#5; r := REAL#2.5;", {"i": 5, "r": 2.5}, N)
    value("divide by zero gives 0", "i := 0; j := 5 / i; d := 5 MOD i; r := 1.0; r := r / 0.0 + 1.0;".replace("/ 0.0", "/ lr"),
          {"j": 0, "d": 0, "r": 1}, N)
    value("overflow to infinity becomes 0", "lr := 1.0e300; lr := lr * 1.0e300;", {"lr": 0}, N)
    value("sqrt", "lr := SQRT(2.0); r := SQRT(lr * lr);", {"lr": 2 ** .5, "r": 2 ** .5}, N)
    value("sqrt of negative", "lr := -1.0; r := SQRT(lr);", {"r": 0}, N)
    value("abs neg min max", "i := ABS(-5); j := MIN(3, 4) + MAX(3, 4); r := ABS(-1.5);", {"i": 5, "j": 7, "r": 1.5}, N)
    value("limit", "i := 50; j := LIMIT(0, i, 10); d := LIMIT(0, -i, 10);", {"j": 10, "d": 0}, N)
    value("sel", "b := TRUE; i := SEL(b, 1, 2); j := SEL(NOT b, 1, 2);", {"i": 2, "j": 1}, N)
    value("scale 4..20 mA", "r := 12.0; lr := SCALE(r, 4.0, 20.0, 0.0, 100.0);", {"lr": 50}, N)
    value("shift", "i := 1; i := SHL(i, 4); u := 16#8000; u := SHR(u, 15); j := SHR(-1, 12);", {"i": 16, "u": 1, "j": 15}, N)
    value("shift too far", "i := 1; j := 99; i := SHL(i, j);", {"i": 0}, N)
    value("bitwise", "u := 16#F0F0 AND 16#FF00; i := 12; j := i XOR 10; ud := NOT ud;", {"u": 0xF000, "j": 6, "ud": 4294967295}, N)
    value("conversions", "r := 2.5; i := REAL_TO_INT(r); r := 3.5; j := REAL_TO_INT(r); d := TRUNC(-2.9);",
          {"i": 2, "j": 4, "d": -2}, N)
    value("conversion saturates", "r := 1.0e9; i := REAL_TO_INT(r); u := REAL_TO_UINT(-r);", {"i": 32767, "u": 0}, N)
    value("conversion wraps ints", "d := 70000; i := DINT_TO_INT(d);", {"i": 4464}, N)
    value("bool conversions", "b := INT_TO_BOOL(5); i := BOOL_TO_INT(b);", {"b": 1, "i": 1}, N)
    value("time", "t := T#1h2m3s4ms; d := TIME_TO_DINT(t); t := T#1.5s * 2 + T#500ms; b := t > T#3s;",
          {"d": 3723004, "t": 3500, "b": 1}, N)
    value("bool from 0 and 1", "b := 1; b2 := 0;", {"b": 1, "b2": 0}, N)


def logic():
    value("and or xor not", "b := TRUE AND NOT FALSE; b2 := TRUE XOR TRUE OR FALSE;", {"b": 1, "b2": 0}, N)
    value("& is AND", "b := TRUE & TRUE;", {"b": 1}, N)
    value("AND before OR", "b := TRUE OR FALSE AND FALSE;", {"b": 1}, N)
    value("compare chain", "i := 5; b := i > 3 AND i <= 5 AND i <> 4;", {"b": 1}, N)
    value("compare mixed", "i := 5; r := 4.9; b := i > r;", {"b": 1}, N)
    value("compare UDINT INT", "ud := 4000000000; i := -1; b := ud > i;", {"b": 1}, N)
    value("inrange", "i := 5; b := INRANGE(i, 1, 5); b2 := INRANGE(i, 6, 9);", {"b": 1, "b2": 0}, N)
    value("literals compare", "b := 1 < 2;", {"b": 1}, N)
    value("case insensitive", "I := 3; if TRUE then J := i; end_if;", {"j": 3}, N)
    value("comments", "(* a \n b *) i := 1; // x\n /* y */ j := 2;", {"i": 1, "j": 2}, N)


def control():
    for x, want in ((1, 10), (2, 20), (3, 30)):
        value(f"if/elsif/else {x}", f"i := {x}; IF i = 1 THEN j := 10; ELSIF i = 2 THEN j := 20; ELSE j := 30; END_IF;", {"j": want}, N)
        value(f"case {x}", f"i := {x}; CASE i OF 1: j := 10; 2, 5: j := 20; ELSE j := 30; END_CASE;", {"j": want}, N)
    value("case range and negative", "i := -3; CASE i OF -5..-1: j := 1; 0: j := 2; END_CASE;", {"j": 1}, N)
    value("case several statements", "i := 2; CASE i OF 1: j := 1; d := 1; 2: j := 2; d := j * 5; END_CASE;", {"j": 2, "d": 10}, N)
    value("case no match keeps", "j := 7; CASE 9 OF 1: j := 1; END_CASE;", {"j": 7}, N)
    value("nested if", "IF TRUE THEN IF FALSE THEN i := 1; ELSE i := 2; END_IF; END_IF;", {"i": 2}, N)
    value("for", "d := 0; FOR i := 1 TO 10 DO d := d + i; END_FOR;", {"d": 55, "i": 10}, N)
    value("for by", "d := 0; FOR i := 10 TO 1 BY -3 DO d := d + i; END_FOR;", {"d": 22}, N)
    value("for never", "d := 0; FOR i := 5 TO 1 DO d := 1; END_FOR;", {"d": 0}, N)
    value("for to the type limit", "d := 0; FOR i := 32766 TO 32767 DO d := d + 1; END_FOR;", {"d": 2}, N)
    value("for variable bound", "j := 4; d := 0; FOR i := 1 TO j DO d := d + 1; END_FOR;", {"d": 4}, N)
    value("nested for, exit", "d := 0; FOR i := 1 TO 5 DO FOR j := 1 TO 5 DO IF j = 3 THEN EXIT; END_IF; d := d + 1; END_FOR; END_FOR;",
          {"d": 10}, N)
    value("while", "i := 0; WHILE i < 7 DO i := i + 2; END_WHILE;", {"i": 8}, N)
    value("while exit", "i := 0; WHILE TRUE DO i := i + 1; IF i > 4 THEN EXIT; END_IF; END_WHILE;", {"i": 5}, N)
    value("repeat", "i := 0; REPEAT i := i + 1; UNTIL i >= 3 END_REPEAT;", {"i": 3}, N)
    value("repeat exit", "i := 0; REPEAT i := i + 1; IF i = 2 THEN EXIT; END_IF; UNTIL FALSE END_REPEAT;", {"i": 2}, N)
    value("return", "i := 1; RETURN; i := 2;", {"i": 1}, N)
    value("values kept between scans", "i := i + 1;", {"i": 5}, N, scans=5)
    value("start value", ";", {"i": 42}, [V("i", "INT", "42")])
    value("constant", "i := LIM * 2;", {"i": 8}, [V("i", "INT"), V("LIM", "INT", "4", "const")])
    A = [V("a", "INT[5]"), V("e", "ARRAY[1..3] OF REAL"), V("i", "INT"), V("s", "DINT")]
    value("arrays", "FOR i := 0 TO 4 DO a[i] := i * i; END_FOR; s := a[2] + a[4]; e[1] := 1.5; e[3] := e[1] * 2.0;",
          {"s": 20, "a[3]": 9, "e[3]": 3}, A)
    r = run(st("i := 7; a[i] := 1;", A, tests=[{"name": "x", "steps": [{"scans": 1}]}]))
    check("index out of range faults", "out of range" in r["tests"][0].get("msg", ""), r["tests"])
    r = run(st("i := 0; e[i] := 1.0;", A, tests=[{"name": "x", "steps": [{"scans": 1}]}]))
    check("index below an array's start faults", "out of range" in r["tests"][0].get("msg", ""), r["tests"])
    r = run(st("WHILE TRUE DO i := 1; END_WHILE;", A, tests=[{"name": "x", "steps": [{"scans": 1}]}]))
    check("endless loop faults", "loop" in r["tests"][0].get("msg", ""), r["tests"])
    r = run(st("REPEAT UNTIL FALSE END_REPEAT;", A, tests=[{"name": "x", "steps": [{"scans": 1}]}]))
    check("empty endless loop faults", "loop" in r["tests"][0].get("msg", ""), r["tests"])


def blocks():
    def seq(name, src, vars, steps):
        r = run(st(src, vars, tests=[{"name": name, "steps": steps}]))
        check(name, not errors(r) and r["testsOk"], errors(r) or r["tests"])
    X = lambda **k: {("P_ST." + a.replace("__", ".")): v for a, v in k.items()}
    vs = [V("x", "BOOL"), V("y", "BOOL"), V("f", "TON"), V("q", "BOOL"), V("et", "TIME")]
    seq("TON", "f(IN := x, PT := T#50ms, Q => q, ET => et);", vs, [
        {"set": X(x=1), "ms": 50, "expect": X(q=0, et=40)}, {"ms": 10, "expect": X(q=1, et=50)},
        {"ms": 100, "expect": X(et=50)}, {"set": X(x=0), "scans": 1, "expect": X(q=0, et=0)},
        {"set": X(x=1), "ms": 30, "expect": X(q=0)}, {"set": X(x=0), "scans": 1}, {"set": X(x=1), "ms": 30, "expect": X(q=0)}])
    vs[2] = V("f", "TOF")
    seq("TOF", "f(IN := x, PT := T#50ms, Q => q);", vs, [
        {"scans": 3, "expect": X(q=0)}, {"set": X(x=1), "expect": X(q=1)}, {"set": X(x=0), "ms": 50, "expect": X(q=1)},
        {"ms": 10, "expect": X(q=0)}, {"ms": 200, "expect": X(q=0)}])
    vs[2] = V("f", "TP")
    seq("TP", "f(IN := x, PT := T#50ms, Q => q);", vs, [
        {"set": X(x=1), "expect": X(q=1)}, {"set": X(x=0), "ms": 40, "expect": X(q=1)}, {"ms": 10, "expect": X(q=0)},
        {"set": X(x=1), "ms": 200, "expect": X(q=0)}, {"set": X(x=0)}, {"set": X(x=1), "expect": X(q=1)}])
    vs[2] = V("f", "TONR")
    seq("TONR", "f(IN := x, R := y, PT := T#50ms, Q => q, ET => et);", vs, [
        {"set": X(x=1), "ms": 40, "expect": X(et=30)}, {"set": X(x=0), "ms": 100, "expect": X(et=30, q=0)},
        {"set": X(x=1), "ms": 30, "expect": X(et=50, q=1)}, {"set": X(y=1), "scans": 1, "expect": X(et=0, q=0)}])
    cv = [V("x", "BOOL"), V("y", "BOOL"), V("z", "BOOL"), V("f", "CTU"), V("n", "DINT")]
    seq("CTU", "f(CU := x, R := y, PV := 2); n := f.CV;", cv, [
        {"set": X(x=1), "scans": 5, "expect": X(n=1, f__Q=0)}, {"set": X(x=0)}, {"set": X(x=1), "expect": X(n=2, f__Q=1)},
        {"set": X(y=1), "expect": X(n=0, f__Q=0)}])
    cv[3] = V("f", "CTD")
    seq("CTD", "f(CD := x, LD := y, PV := 2); n := f.CV;", cv, [
        {"set": X(y=1), "expect": X(n=2, f__Q=0)}, {"set": X(y=0, x=1), "expect": X(n=1)}, {"set": X(x=0)},
        {"set": X(x=1), "expect": X(n=0, f__Q=1)}])
    cv[3] = V("f", "CTUD")
    seq("CTUD", "f(CU := x, CD := y, R := z, LD := FALSE, PV := 2); n := f.CV;", cv, [
        {"set": X(x=1), "expect": X(n=1)}, {"set": X(x=0, y=1), "expect": X(n=0, f__QD=1)}, {"set": X(x=1, y=0), "scans": 1},
        {"set": X(z=1), "expect": X(n=0)}])
    seq("R_TRIG F_TRIG", "r(CLK := x); f(CLK := x); IF r.Q THEN n := n + 1; END_IF; IF f.Q THEN n := n + 10; END_IF;",
        [V("x", "BOOL"), V("r", "R_TRIG"), V("f", "F_TRIG"), V("n", "DINT")],
        [{"scans": 3, "expect": X(n=0)}, {"set": X(x=1), "scans": 3, "expect": X(n=1)}, {"set": X(x=0), "scans": 3, "expect": X(n=11)}])
    seq("SR RS", "s(S1 := x, R := y); r(S := x, R1 := y);",
        [V("x", "BOOL"), V("y", "BOOL"), V("s", "SR"), V("r", "RS")],
        [{"set": X(x=1), "expect": X(s__Q1=1, r__Q1=1)}, {"set": X(y=1), "expect": X(s__Q1=1, r__Q1=0)},
         {"set": X(x=0), "expect": X(s__Q1=0, r__Q1=0)}])
    # own blocks
    dbl = {"name": "Double", "lang": "ST", "vars": [V("a", "INT", kind="input"), V("out", "INT", kind="output"), V("n", "DINT")],
           "source": "n := n + 1; IF a > 100 THEN out := 0; RETURN; END_IF; out := a * 2;"}
    two = {"name": "Twice", "lang": "ST", "vars": [V("a", "INT", kind="input"), V("out", "INT", kind="output"), V("x", "Double"), V("y", "Double")],
           "source": "x(a := a); y(a := x.out); out := y.out;"}
    value("own block, two instances", "p(a := 5); q(a := 7, out => i); j := p.out;", {"i": 14, "j": 10},
          [V("i", "INT"), V("j", "INT"), V("p", "Double"), V("q", "Double")], blocks=[dbl])
    value("RETURN leaves only the block", "p(a := 200); j := 5;", {"j": 5}, [V("j", "INT"), V("p", "Double")], blocks=[dbl])
    value("block in block", "p(a := 3); i := p.out;", {"i": 12}, [V("i", "INT"), V("p", "Twice")], blocks=[dbl, two])
    error("block containing itself", "p();", "contains itself", [V("p", "Rec")],
          blocks=[{"name": "Rec", "lang": "ST", "vars": [V("r", "Rec")], "source": "r();"}])
    error("blocks containing each other", "p();", "contains itself", [V("p", "A1")],
          blocks=[{"name": "A1", "lang": "ST", "vars": [V("r", "B1")], "source": "r();"},
                  {"name": "B1", "lang": "ST", "vars": [V("r", "A1")], "source": "r();"}])
    error("private variable of a block", "i := p.n;", "no input or output", [V("i", "DINT"), V("p", "Double")], blocks=[dbl])
    error("block cannot see program variables", "p(a := 1); i := 1;", "not declared", [V("i", "INT"), V("p", "Bad")],
          blocks=[{"name": "Bad", "lang": "ST", "vars": [V("a", "INT", kind="input")], "source": "i := a;"}])


def tags():
    value("tag", "ud := meter1.p_imp;", {"ud": 5}, N, {"meter1.p_imp": 5})
    value("scaled tag is LREAL", "lr := meter1.u_l1;", {"lr": 230.5}, N, {"meter1.u_l1": 230.5})
    value("tag in upper case", "ud := METER1.P_IMP;", {"ud": 5}, N, {"meter1.p_imp": 5})
    value("quality good", "b := meter1.p_imp.OK;", {"b": 1}, N, {"meter1.p_imp": 5})
    value("hold", "ud := meter1.p_imp; b := meter1.p_imp.OK;", {"ud": 0, "b": 0}, N, {"meter1.p_imp.OK": False})
    value("substitute", "ud := meter1.p_imp;", {"ud": 99}, N, {"meter1.p_imp.OK": False},
          inputs={"meter1.p_imp": {"policy": "substitute", "value": 99}})
    r = run(st("ud := meter1.p_imp;", N, tests=[{"name": "h", "steps": [
        {"set": {"meter1.p_imp": 7}, "expect": {"P_ST.ud": 7}}, {"set": {"meter1.p_imp.OK": False}, "expect": {"P_ST.ud": 7}}]}]))
    check("last value is held", r["testsOk"], r["tests"])
    value("register", "u := %R6500; r := %R6510:REAL; %R6600 := u + 1; %R6602:DINT := -5; i := DINT_TO_INT(%R6602:DINT);",
          {"u": 3, "r": 1.5, "%R6600": 4, "i": -5}, N, {"%R6500": 3, "%R6510:REAL": 1.5})
    value("io", "io.do1 := io.di1 AND NOT io.di2;", {"io.do1": 1}, N, {"io.di1": 1})
    value("plc variable, both spellings", "plc.level := 2.5; r := level;", {"plc.level": 2.5, "r": 2.5}, N,
          globals=[V("level", "REAL")])
    error("unknown tag", "r := meter9.x;", "no tag", N, line=1)
    error("unknown name", "\n\nr := xyz;", "not declared", N, line=3)
    error("text tag", "i := modbus1.name;", "text", N)
    error("writing a tag", "modbus1.temp := 1.0;", "cannot be written", N)
    error("writing a quality", "modbus1.temp.OK := TRUE;", "cannot be written", N)
    error("writing an input", "io.di1 := TRUE;", "cannot be written", N)
    error("no such output", "io.do9 := TRUE;", "no tag", N)
    error("writing a system register", "%R100 := 1;", "only registers from 6000", N)
    error("writing a tag's register", "%R6101 := 1;", "used by tag meter1.p_imp", N)
    error("overlap from below", "%R6099:REAL := 1.0;", "used by tag", N)
    error("PLC tag area", "%R48000 := 1;", "used for PLC tags", N)
    error("register out of range", "i := %R50000;", "", N)
    error("overlapping registers", "%R7000:DINT := 1; %R7001 := 1;", "overlaps", N)
    error("reserved plc name", ";", "used by the system", N, globals=[V("state", "INT")])
    warning("quality not checked", "io.do1 := modbus1.temp > 5.0;", ".OK is never checked", N)
    warning("unused variable", ";", "never used", [V("zz", "INT")])


def diagnostics():
    for name, src, text, line in (
        ("missing ;", "i := 1\nj := 2;", "\";\" is missing", 2),
        ("missing END_IF", "IF b THEN\ni := 1;", "END_IF is missing", None),
        ("missing THEN", "IF b i := 1; END_IF;", "THEN is missing", 1),
        ("wrong assign", "i = 5;", "\":=\" is missing", 1),
        ("int from real", "i := 1.5;", "INT is needed", 1),
        ("int from REAL", "i := r;", "REAL_TO_INT", 1),
        ("narrowing", "i := d;", "DINT_TO_INT", 1),
        ("too big", "i := 40000;", "does not fit INT", 1),
        ("bool from int", "b := 5;", "BOOL is needed", 1),
        ("IF needs bool", "IF i THEN j := 1; END_IF;", "needs a condition", 1),
        ("bool arithmetic", "i := b + 1;", "cannot calculate", 1),
        ("time and number", "t := t + 5;", "not possible with TIME", 1),
        ("bad time", "t := T#5x;", "is not a time", 1),
        ("const division by zero", "i := 1 / 0;", "division by zero", 1),
        ("unclosed comment", "i := 1; (* x", "not closed", 1),
        ("stray END_IF", "i := 1; END_IF;", "does not belong here", 1),
        ("EXIT outside", "EXIT;", "inside a loop", 1),
        ("missing )", "i := (1 + 2;", "\")\" is missing", 1),
        ("wrong function", "r := ABS();", "", 1),
        ("function arguments", "i := MIN(1);", "needs 2 values", 1),
        ("power", "r := 2.0 ** 3.0;", "** is not supported", 1),
        ("VAR in text", "VAR x : INT; END_VAR i := 1;", "Variables table", 1),
        ("bad character", "i := 1 ? 2;", "", 1),
        ("not an array", "i[2] := 1;", "is not an array", 1),
        ("member of a number", "i.x := 1;", "is not a block", 1),
        ("string", "i := 'abc';", "", 1),
    ):
        error(name, src, text, N, line)
    error("constant array index", "a[9] := 1;", "outside", [V("a", "INT[3]")])
    error("array without index", "a := 1;", "is an array", [V("a", "INT[3]")])
    error("writing a constant", "c := 1;", "cannot be written", [V("c", "INT", "1", "const")])
    error("block without output", "i := f;", "is a block", [V("i", "INT"), V("f", "TON")])
    error("block input by position", "f(TRUE);", "by name", [V("f", "TON")])
    error("no such member", "f(XX := TRUE);", "has no", [V("f", "TON")])
    error("output as input", "f(Q := TRUE);", "is an output", [V("f", "TON")])
    error("declared twice", ";", "declared twice", [V("a", "INT"), V("A", "INT")])
    error("reserved word", ";", "reserved", [V("end_if", "INT")])
    error("bad name", ";", "not a valid name", [V("1a", "INT")])
    error("bad type", ";", "is not a type", [V("a", "STRINGX")])
    error("bad start value", ";", "INT", [V("a", "INT", "1.5")])
    error("start value not constant", ";", "not declared", [V("a", "INT"), V("c", "INT", "a + 1")])
    error("constant without value", ";", "needs a value", [V("c", "INT", kind="const")])
    r = run({"cycleMs": 10, "programs": [{"name": "Abc", "lang": "ST", "source": ";"}]})
    check("name needs _ST", any("_ST" in d["msg"] for d in errors(r)), r["diags"])
    r = run({"cycleMs": 10, "programs": [{"name": "Abc_ST", "lang": "LD", "rungs": []}]})
    check("name needs _LD", any("_LD" in d["msg"] for d in errors(r)), r["diags"])
    r = run({"cycleMs": 1, "programs": []})
    check("cycle time limits", errors(r), r["diags"])
    big = "".join(f"i := i + {k % 50};\n" for k in range(4000))
    r = run(st(big, N))
    check("project too big", any("too big" in d["msg"] for d in errors(r)), errors(r)[:1])
    r = run(st("FOR i := 1 TO 5000 DO FOR j := 1 TO 20 DO d := d + 1; END_FOR; END_FOR;", N))
    check("too long for the cycle", any("half of the" in d["msg"] for d in errors(r)), errors(r))
    r = run(st("i := 1;\ni := ;\nj := ;\n", N))
    check("several errors reported", {d["line"] for d in errors(r)} >= {2, 3}, errors(r))
    r = run(st("(" * 3000 + "1" + ")" * 3000 + ";", N))
    check("deep nesting refused", errors(r), "")
    r = run(st("i := " + "(" * 3000 + "1" + ")" * 3000 + ";", N))
    check("deep expression refused", any("deep" in d["msg"] for d in errors(r)), errors(r)[:2])
    r = run(st("IF b THEN " * 500 + "END_IF;" * 500, N))
    check("deep statements refused", any("deep" in d["msg"] for d in errors(r)), errors(r)[:2])


def ladder():
    n = [0]

    def el(t, v="", **kw):
        n[0] += 1
        return {"id": f"e{n[0]}", "t": t, "v": v, **kw}

    def box(fn, inst=None, out=None, **i):
        e = el("box", fn=fn, **{"in": i, "out": out or {}})
        if inst:
            e["inst"] = inst
        return e

    def rung(*items, **kw):
        return {"logic": {"t": "ser", "items": list(items)}, **kw}

    def par(*b):
        return {"t": "par", "branches": [{"t": "ser", "items": x if isinstance(x, list) else [x]} for x in b]}

    def prog(rungs, vars=(), tests=(), **kw):
        return {"cycleMs": 10, "tests": list(tests), **kw,
                "programs": [{"name": "L_LD", "lang": "LD", "vars": list(vars), "rungs": rungs}]}

    def seq(name, rungs, vars, steps, **kw):
        r = run(prog(rungs, vars, [{"name": name, "steps": steps}], **kw))
        check(name, not errors(r) and r["testsOk"], errors(r) or r["tests"])
        return r

    B = [V("a", "BOOL"), V("b", "BOOL"), V("c", "BOOL"), V("q", "BOOL"), V("n", "INT"), V("x", "REAL")]
    X = lambda **k: {"L_LD." + a.replace("__", "."): v for a, v in k.items()}
    for a in (0, 1):
        for b in (0, 1):
            for c in (0, 1):
                seq(f"(a OR b) AND NOT c {a}{b}{c}", [rung(par(el("no", "a"), el("no", "b")), el("nc", "c"), el("coil", "q"))], B,
                    [{"set": X(a=a, b=b, c=c), "expect": X(q=int((a or b) and not c))}])
                seq(f"nested branches {a}{b}{c}",
                    [rung(par([el("no", "a"), par(el("no", "b"), el("no", "c"))], [el("nc", "a"), el("nc", "b")]), el("coil", "q"))], B,
                    [{"set": X(a=a, b=b, c=c), "expect": X(q=int((a and (b or c)) or (not a and not b)))}])
    seq("seal-in", [rung(par(el("no", "a"), el("no", "q")), el("nc", "b"), el("coil", "q"))], B, [
        {"set": X(a=1), "expect": X(q=1)}, {"set": X(a=0), "scans": 3, "expect": X(q=1)}, {"set": X(b=1), "expect": X(q=0)}])
    seq("set, reset", [rung(el("no", "a"), el("set", "q")), rung(el("no", "b"), el("rst", "q"))], B, [
        {"set": X(a=1), "expect": X(q=1)}, {"set": X(a=0), "expect": X(q=1)}, {"set": X(b=1), "expect": X(q=0)}])
    seq("negated coil", [rung(el("no", "a"), el("ncoil", "q"))], B, [{"expect": X(q=1)}, {"set": X(a=1), "expect": X(q=0)}])
    seq("edge contacts", [rung(el("pos", "a"), box("ADD", A="n", B="1", out={"OUT": "n"})),
                          rung(el("neg", "a"), box("ADD", A="n", B="10", out={"OUT": "n"}))], B,
        [{"scans": 2, "expect": X(n=0)}, {"set": X(a=1), "scans": 3, "expect": X(n=1)}, {"set": X(a=0), "scans": 3, "expect": X(n=11)}])
    seq("two coils in parallel", [rung(el("no", "a"), par(el("coil", "b"), [el("no", "c"), el("coil", "q")]))], B,
        [{"set": X(a=1), "expect": X(b=1, q=0)}, {"set": X(c=1), "expect": X(q=1)}])
    seq("compare", [rung(box("GT", A="n", B="5"), box("INRANGE", IN="x", LO="1.0", HI="2.0"), el("coil", "q"))], B,
        [{"set": X(n=6, x=1.5), "expect": X(q=1)}, {"set": X(x=2.5), "expect": X(q=0)}, {"set": X(x=1.5, n=5), "expect": X(q=0)}])
    seq("math only with power", [rung(el("no", "a"), box("MUL", A="n", B="2", out={"OUT": "n"}))], B,
        [{"set": X(n=3), "scans": 1, "expect": X(n=3)}, {"set": X(a=1), "scans": 2, "expect": X(n=12)}])
    seq("expressions as operands", [rung(el("no", "a AND n > 2"), el("coil", "q"))], B, [{"set": X(a=1, n=3), "expect": X(q=1)}])
    seq("move, scale", [rung(box("SCALE", IN="n", IN_MIN="0", IN_MAX="10", OUT_MIN="0.0", OUT_MAX="5.0", out={"OUT": "x"}))], B,
        [{"set": X(n=4), "expect": X(x=2)}])
    T = B + [V("t1", "TON"), V("cu", "CTU"), V("ud", "CTUD"), V("et", "TIME"), V("cv", "DINT"), V("rt", "R_TRIG"), V("srl", "SR")]
    seq("TON box", [rung(el("no", "a"), box("TON", "t1", PT="T#50ms", out={"ET": "et"}), el("coil", "q"))], T,
        [{"set": X(a=1), "ms": 50, "expect": X(q=0, et=40)}, {"scans": 1, "expect": X(q=1)}, {"set": X(a=0), "expect": X(q=0)}])
    seq("CTU box", [rung(el("no", "a"), box("CTU", "cu", R="b", PV="2", out={"CV": "cv"}), el("coil", "q"))], T,
        [{"set": X(a=1), "expect": X(cv=1)}, {"set": X(a=0)}, {"set": X(a=1), "expect": X(cv=2, q=1)}, {"set": X(b=1), "expect": X(cv=0, q=0)}])
    seq("CTU without reset", [rung(el("no", "a"), box("CTU", "cu", PV="2"), el("coil", "q"))], T, [{"set": X(a=1), "expect": X(q=0)}])
    seq("CTUD box", [rung(el("no", "a"), box("CTUD", "ud", CD="b", PV="5", out={"CV": "cv"}))], T,
        [{"set": X(a=1), "expect": X(cv=1)}, {"set": X(a=0, b=1), "expect": X(cv=0)}])
    seq("R_TRIG box", [rung(el("no", "a"), box("R_TRIG", "rt"), box("ADD", A="n", B="1", out={"OUT": "n"}))], T,
        [{"set": X(a=1), "scans": 4, "expect": X(n=1)}])
    seq("SR box", [rung(el("no", "a"), box("SR", "srl", R="b"), el("coil", "q"))], T,
        [{"set": X(a=1), "expect": X(q=1)}, {"set": X(a=0), "expect": X(q=1)}, {"set": X(b=1), "expect": X(q=0)}])
    dbl = {"name": "Double", "lang": "LD", "vars": [V("i", "INT", kind="input"), V("o", "INT", kind="output")],
           "rungs": [rung(box("MUL", A="i", B="2", out={"OUT": "o"}))]}
    seq("own ladder block", [rung(el("no", "a"), box("Double", "d", i="n", out={"o": "n"}))], B + [V("d", "Double")],
        [{"set": X(n=3), "expect": X(n=3)}, {"set": X(a=1), "expect": X(n=6)}], blocks=[dbl])
    seq("disabled rung", [rung(el("coil", "q"), disabled=True)], B, [{"expect": X(q=0)}] if False else [{"scans": 1, "expect": X(q=0)}])
    r = seq("outputs and tags", [rung(box("GT", A="modbus1.temp", B="30.0"), el("no", "modbus1.temp.OK"), el("coil", "io.do2"))], B,
            [{"set": {"modbus1.temp": 31}, "expect": {"io.do2": 1}}, {"set": {"modbus1.temp.OK": 0}, "expect": {"io.do2": 0}}])
    check("probes for the online view", len(r["probes"]["L_LD"]) == 3, r.get("probes"))

    def err(name, rungs, text, sev="error", vars=B):
        r = run(prog(rungs, vars))
        d = [x for x in r["diags"] if x["sev"] == sev and text in x["msg"]]
        check(name, d, r["diags"])
        return d
    d = err("contact without name", [rung(el("no", "a"), el("coil", "q")), rung(el("no", ""), el("coil", "q"))], "is missing")
    check("error names rung and element", d and d[0]["line"] == 2 and d[0].get("elem"), d)
    err("contact not BOOL", [rung(el("no", "n"), el("coil", "q"))], "needs BOOL")
    err("coil not BOOL", [rung(el("no", "a"), el("coil", "n"))], "needs BOOL")
    err("coil on an input", [rung(el("no", "a"), el("coil", "io.di1"))], "cannot be written")
    err("junk after operand", [rung(el("no", "a b"), el("coil", "q"))], "not expected")
    err("missing parameter", [rung(box("GT", A="n"), el("coil", "q"))], "B is missing")
    err("missing OUT", [rung(box("ADD", A="n", B="1"))], "OUT is missing")
    err("instance missing", [rung(box("TON", PT="T#1s"))], "needs a name")
    err("instance not declared", [rung(box("TON", "zz", PT="T#1s"))], "not declared")
    err("instance of another type", [rung(box("TON", "cu", PT="T#1s"))], "not declared as TON", vars=T)
    err("wrong time", [rung(box("TON", "t1", PT="5"))], "TIME is needed", vars=T)
    err("unknown box", [rung(box("FOO", "t1"))], "is not a block", vars=T)
    err("unknown element", [rung({"t": "zap"})], "unknown ladder element")
    err("empty rung", [rung()], "empty", "warning")
    err("rung without coil", [rung(el("no", "a"))], "does nothing", "warning")
    err("two coils", [rung(el("no", "a"), el("coil", "q")), rung(el("no", "b"), el("coil", "q"))], "two coils", "warning")
    err("two coils on an output", [rung(el("no", "a"), el("coil", "io.do1")), rung(el("no", "b"), el("coil", "io.do1"))], "two coils", "warning")
    err("empty branch", [rung(par(el("no", "a"), []), el("coil", "q"))], "branch is empty")
    deep = el("no", "a")
    for _ in range(60):
        deep = {"t": "ser", "items": [deep]}
    err("deep ladder refused", [rung(deep)], "deep")


def several_programs():
    p = {"cycleMs": 10, "globals": [V("g", "INT"), V("keep", "DINT", retain=True)],
         "programs": [{"name": "A_ST", "lang": "ST", "source": "g := g + 1;"},
                      {"name": "B_ST", "lang": "ST", "every": 5, "vars": [V("n", "INT")], "source": "n := n + 1;"},
                      {"name": "Off_ST", "lang": "ST", "enabled": False, "source": "error here;"}],
         "tests": [{"name": "every", "steps": [{"scans": 20, "expect": {"plc.g": 20, "B_ST.n": 4}}]}]}
    r = run(p)
    check("order, every, disabled program", r["ok"] and r["testsOk"], r.get("tests") or r["diags"])
    check("PLC tags listed", [t["id"] for t in r["plcTags"]] == ["plc.g", "plc.keep"], r["plcTags"])
    p["programs"].append({"name": "C_ST", "lang": "ST", "source": "g := 0;"})
    r = run(p)
    check("two programs write one variable", any("two programs" in d["msg"] for d in r["diags"]), r["diags"])
    p["tests"] = [{"name": "bad", "steps": [{"expect": {"plc.g": 999}}]}, {"name": "no id", "steps": [{"set": {"nope.x": 1}}]}]
    r = run(p)
    check("failing tests reported", not r["testsOk"] and "expected 999" in r["tests"][0]["msg"] and "not used" in r["tests"][1]["msg"], r["tests"])


def simulator():
    p = {"project": {"cycleMs": 10, "programs": [{"name": "S_ST", "lang": "ST", "vars": [V("n", "INT"), V("r", "REAL")],
         "source": "n := n + 1; r := r + 0.5; io.do1 := io.di1;"}]}, "tags": TAGS}
    s = subprocess.Popen([PLCC, "sim"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def ask(o):
        s.stdin.write(json.dumps(o) + "\n")
        s.stdin.flush()
        return json.loads(s.stdout.readline())
    rep = ask(p)
    cell = {y["name"]: y["cell"] for y in rep["symbols"]}
    check("sim starts", rep["ok"], rep["diags"])
    a = ask({"cmd": "step", "scans": 3, "set": {"io.di1": True}, "i": [cell["S_ST.n"], 99999, -1], "f": [cell["S_ST.r"]]})
    check("sim step", a["scans"] == 3 and a["i"] == [0, None, None] or a["i"][0] in (0, 3), a)
    a = ask({"cmd": "get", "i": [cell["S_ST.n"]], "f": [cell["S_ST.r"]]})
    check("sim values", a["i"] == [3] and a["f"] == [1.5], a)
    check("sim inputs", a["inputs"]["io.di1"] == {"v": True, "ok": True}, a)
    a = ask({"cmd": "get", "set": {"nope": 1}})
    check("sim wrong name", "error" in a, a)
    ask({"cmd": "run"})
    import time
    time.sleep(0.5)
    a = ask({"cmd": "pause"})
    check("sim runs in real time", 35 <= a["scans"] - 3 <= 70, a["scans"])
    a = ask({"cmd": "restart", "i": [cell["S_ST.n"]]})
    check("sim restart", a["scans"] == 0 and a["i"] == [0], a)
    s.stdin.write("not json\n")
    s.stdin.flush()
    check("sim survives junk", "scans" in json.loads(s.stdout.readline()), "")
    s.stdin.close()
    check("sim ends", s.wait(5) == 0, "")


def fuzz(n):
    """Random damage must never crash the compiler (run with sanitizers)."""
    rnd = random.Random(1)
    words = ["IF", "THEN", "ELSE", "END_IF", "FOR", "TO", "DO", "END_FOR", "CASE", "OF", "END_CASE", "WHILE", "END_WHILE", "REPEAT",
             "UNTIL", "END_REPEAT", "EXIT", "RETURN", "i", "r", "b", "a", "f", "f.Q", "meter1.p_imp", "io.do1", "%R7000:REAL", ":=", "=", "<>",
             "(", ")", "[", "]", ";", ",", ":", "..", "+", "-", "*", "/", "MOD", "NOT", "AND", "OR", "1", "2.5", "T#1s", "16#FF", "TRUE", "ABS(", "MIN(",
             "=>", "f(", "IN", "PT", "(*", "*)", "//", "\n", "'", "?", "REAL_TO_INT(", "p(", "plc.g", "\x01", "é"]
    vs = [V("i", "INT"), V("r", "REAL"), V("b", "BOOL"), V("a", "INT[4]"), V("f", "TON"), V("p", "Blk")]
    blk = [{"name": "Blk", "lang": "ST", "vars": [V("x", "INT", kind="input"), V("y", "INT", kind="output")], "source": "y := x;"}]
    for k in range(n):
        src = " ".join(rnd.choice(words) for _ in range(rnd.randint(1, 60)))
        run(st(src, vs, [V("g", "INT")], blocks=blk, tests=[{"name": "t", "steps": [{"scans": 3}]}]))

    def junk(d):
        c = rnd.random()
        if d > 4 or c < .3:
            return rnd.choice([None, True, 1, -1, 2.5, "", "a", "b AND", "x" * 300, "TON", 1 << 40, "INT[99999]", "no", "ser"])
        if c < .6:
            return [junk(d + 1) for _ in range(rnd.randint(0, 4))]
        keys = ["programs", "name", "lang", "vars", "rungs", "logic", "t", "items", "branches", "v", "fn", "in", "out", "inst", "type", "init",
                "kind", "source", "globals", "blocks", "tests", "steps", "set", "expect", "cycleMs", "every", "inputs", "outputs", "hold", "id"]
        return {rnd.choice(keys): junk(d + 1) for _ in range(rnd.randint(0, 6))}
    for k in range(n):
        p = junk(0)
        if rnd.random() < .7:
            p = {"cycleMs": 10, "programs": [{"name": "L_LD", "lang": "LD", "vars": vs[:5], "rungs": [{"logic": {"t": "ser", "items": [
                {"t": rnd.choice(["no", "coil", "box", "par", "ser", "set"]), "id": junk(5), "v": rnd.choice(["a", "b", "i", "f", "a[1]", "a[i]", junk(5)]),
                 "fn": rnd.choice(["TON", "ADD", "GT", "MOVE", junk(5)]), "inst": rnd.choice(["f", junk(5)]), "in": junk(2), "out": junk(2),
                 "branches": junk(2), "items": junk(2)} for _ in range(3)]}}]}], "tests": junk(2), "inputs": junk(2), "outputs": junk(2)}
        run(p)
    for txt in ("", "{", "[]", "null", '{"project":', "\0\0", '{"project":{}}', "[" * 5000):
        p = subprocess.run([PLCC, "test"], input=txt, text=True, capture_output=True, timeout=30)
        check(f"input {txt[:12]!r}", p.returncode == 0 and not p.stderr, p.stderr[:300])
    check("random projects never crash the compiler", True)


if __name__ == "__main__":
    for part in (arithmetic, logic, control, blocks, tags, diagnostics, ladder, several_programs, simulator):
        f0, t0 = fails, total
        part()
        print(f"  {'ok  ' if fails == f0 else 'FAIL'}  {part.__name__}: {total - t0 - (fails - f0)}/{total - t0}")
    fuzz(int(os.environ.get("FUZZ", "300")))
    print(f"{total - fails}/{total}" + ("  ALL PASS" if not fails else f"  {fails} FAILED"))
    sys.exit(1 if fails else 0)
