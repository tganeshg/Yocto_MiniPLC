#!/usr/bin/env python3
"""
plc-runtime on the PC, with files instead of GPIO: states, outputs, faults, crashes,
program change while running, retained variables, tags. Started by run_host_test.sh
(PLCC, PLCRT, RTTOOL). No real-time checks here: see run_jitter_test.py.
"""
import json
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

PLCC, PLCRT, TOOL = (os.environ[k] for k in ("PLCC", "PLCRT", "RTTOOL"))
D = tempfile.mkdtemp(prefix="plcrt")
ENV = dict(os.environ, PLC_DIR=D, PLC_SOCKET=D + "/s", PLC_IO_FILE=D + "/io")
TAGS = [{"id": "meter1.p_imp", "type": "u32", "scale": 1, "offset": 0, "address": 6100, "words": 2, "source": "dlms"},
        {"id": "modbus1.temp", "type": "f32", "scale": 1, "offset": 0, "address": 6200, "words": 2, "source": "modbus"}]
fails = total = 0


def check(name, ok, detail=""):
    global fails, total
    total += 1
    fails += 0 if ok else 1
    if not ok:
        print(f"  FAIL  {name}   [{detail}]")


def tool(*a):
    return subprocess.run([TOOL, *map(str, a)], capture_output=True, text=True, env=ENV).stdout.strip()


def status():
    return json.loads(tool("status") or "{}")


def wait(fn, sec=3.0):
    end = time.time() + sec
    while time.time() < end:
        if fn():
            return True
        time.sleep(0.02)
    return False


def di(v):
    with open(ENV["PLC_IO_FILE"], "r+b") as f:
        f.write(struct.pack("<I", v))


def do():
    with open(ENV["PLC_IO_FILE"], "rb") as f:
        return struct.unpack("<II", f.read(8))[1]


def cmd(c):
    end = time.time() + 1
    while True:
        s = socket.socket(socket.AF_UNIX)
        s.settimeout(10)
        try:
            s.connect(ENV["PLC_SOCKET"])
            break
        except ConnectionRefusedError:               # for about 30 ms after a crash nobody listens
            s.close()
            if time.time() > end:
                raise
            time.sleep(0.01)
    s.send(c.encode() + b"\n")
    r = s.recv(300).decode().strip()
    s.close()
    return r


def build(src, vars=(), globals=(), **kw):
    p = {"cycleMs": 10, "globals": list(globals), **kw,
         "programs": [{"name": "P_ST", "lang": "ST", "vars": list(vars), "source": src}]}
    r = subprocess.run([PLCC, "build", D + "/applied.img"], input=json.dumps({"project": p, "tags": TAGS}), text=True, capture_output=True)
    rep = json.loads(r.stdout)
    assert rep["ok"], rep["diags"]
    return rep


def start():
    p = subprocess.Popen([PLCRT], env=ENV, stderr=open(D + "/log", "a"))
    wait(lambda: os.path.exists(ENV["PLC_SOCKET"]) and status().get("cycles", 0) > 2)
    return p


def worker(p):
    return int(subprocess.run(["pgrep", "-P", str(p.pid)], capture_output=True, text=True).stdout.split()[0])


def kill_worker(p, sig=signal.SIGKILL):
    w = worker(p)
    os.kill(w, sig)
    wait(lambda: subprocess.run(["pgrep", "-P", str(p.pid)], capture_output=True, text=True).stdout.split() not in ([], [str(w)]))


def main():
    tool("publish")
    p = start()
    try:
        s = status()
        check("starts stopped without a program", s["state"] == 0 and s["crc"] == 0, s)
        check("run without a program", cmd("run").startswith("error"), "")
        check("unknown command", cmd("xx").startswith("error"), "")
        V = lambda n, t, **k: {"name": n, "type": t, **k}
        G = [V("level", "REAL"), V("count", "DINT", retain=True), V("sp", "REAL"), V("sw", "BOOL"), V("u", "UINT"), V("arr", "INT[2]"), V("MixedCase", "DINT")]
        main_src = ("io.do1 := io.di1; io.do2 := TRUE; count := count + 1; level := modbus1.temp; %R7000 := 77; n := n + 1;"
                    " io.do3 := sw; %R7001 := u; arr[0] := 1;")
        rep = build(main_src, [V("n", "DINT")], G, outputs={"hold": [False, True, False, False]})
        check("apply", cmd("apply") == "ok", "")
        check("still stopped, outputs off", status()["state"] == 0 and do() == 0, status())
        check("run", cmd("run") == "ok" and status()["state"] == 1, status())
        check("output on", wait(lambda: do() == 2), do())
        di(1)
        check("input to output", wait(lambda: do() == 3), do())
        di(0)
        check("and off", wait(lambda: do() == 2), do())
        n_cell = [y["cell"] for y in rep["symbols"] if y["name"] == "P_ST.n"][0]
        a = int(tool("cell", n_cell))
        time.sleep(0.5)
        b = int(tool("cell", n_cell))
        check("cycle time about 10 ms, online values", 40 <= b - a <= 62, b - a)
        check("register written", wait(lambda: tool("reg", 7000) == "77"), tool("reg", 7000))
        tool("tag", "modbus1.temp", 21.5)
        check("tag in, PLC tag out", wait(lambda: tool("get", "plc.level") == "21.5 good"), tool("get", "plc.level"))
        tool("fail", "modbus1.temp")
        time.sleep(0.1)
        check("bad tag: last value held", tool("get", "plc.level") == "21.5 good", tool("get", "plc.level"))
        check("plc.state tag", wait(lambda: tool("get", "plc.state") == "1 good"), tool("get", "plc.state"))
        di(1)
        check("io tag", wait(lambda: tool("get", "io.di1") == "1 good" and tool("get", "io.do1") == "1 good"), tool("get", "io.di1"))

        print("  set from the display (design 05)")
        cell_of = lambda nm: [y["cell"] for y in rep["symbols"] if y["name"] == nm][0]
        real = lambda nm: struct.unpack("<d", struct.pack("<q", int(tool("cell", cell_of(nm)))))[0]
        check("set a REAL", cmd("set plc.sp 4.2") == "ok" and abs(real("plc.sp") - 4.2) < 1e-6, real("plc.sp"))
        check("set a BOOL: the program uses it", cmd("set plc.sw 1") == "ok" and wait(lambda: do() & 4), do())
        check("set a UINT: the program uses it", cmd("set plc.u 65535") == "ok" and wait(lambda: tool("reg", 7001) == "65535"), tool("reg", 7001))
        for c, want in [("set plc.sw 2", "plc.sw takes 0 or 1"), ("set plc.u -1", "plc.u takes 0 to 65535"),
                        ("set plc.u 1.5", "plc.u takes whole numbers"), ("set plc.sp 1e39", "plc.sp takes"),
                        ("set plc.sp abc", "abc is not a number"), ("set plc.sp nan", "nan is not a number"),
                        ("set plc.nothing 1", "the program has no variable plc.nothing"), ("set plc.arr 1", "plc.arr is an array"),
                        ("set io.do1 1", "only PLC variables"), ("set P_ST.n 5", "only PLC variables"), ("set plc.sp", "use: set")]:
            r = cmd(c)
            check(f"refused: {c}", r == "error " + want or (r.startswith("error " + want)), r)
        check("a name in mixed case, by its tag (lower case)", cmd("set plc.mixedcase -7") == "ok" and int(tool("cell", cell_of("plc.MixedCase"))) == -7,
              (cmd("set plc.mixedcase -7"), tool("cell", cell_of("plc.MixedCase"))))
        check("refusals change nothing", tool("reg", 7001) == "65535" and abs(real("plc.sp") - 4.2) < 1e-6, (tool("reg", 7001), real("plc.sp")))
        log = open(D + "/log").read()
        check("each change is logged with the old value", "[PLC] plc.sp set to 4.19999980926514 (was 0)" in log and "[PLC] plc.sw set to TRUE (was FALSE)" in log, log[-400:])
        check("and back", cmd("set plc.sw 0") == "ok" and wait(lambda: not do() & 4), do())

        print("  stop and hold")
        check("stop", cmd("stop") == "ok" and status()["state"] == 0, status())
        check("io.do1 off, io.do2 held", wait(lambda: do() == 2), do())
        time.sleep(2.2)
        c0 = float(tool("get", "plc.count").split()[0])
        check("PLC tags go stale when stopped", tool("get", "plc.level").endswith("stale"), tool("get", "plc.level"))
        check("I/O tags stay good", tool("get", "io.di1") == "1 good", tool("get", "io.di1"))
        check("set while stopped: refused", cmd("set plc.sp 1") == "error the PLC is not running", cmd("set plc.sp 1"))
        cmd("run")
        time.sleep(0.1)
        check("restart resets values", int(tool("cell", n_cell)) < 30, tool("cell", n_cell))
        c1 = float(tool("get", "plc.count").split()[0])
        check("but not retained ones", c0 > 50 and c1 >= c0, (c0, c1))

        print("  change while running")
        rep = build(main_src + " extra := 5;", [V("n", "DINT"), V("extra", "INT")], G, outputs={"hold": [False, True, False, False]})
        before, m0 = int(tool("cell", n_cell)), status()["missed"]
        check("apply while running", cmd("apply") == "ok", "")
        n_cell = [y["cell"] for y in rep["symbols"] if y["name"] == "P_ST.n"][0]
        s = status()
        check("keeps running", s["state"] == 1 and s["crc"] == int(rep["hash"], 16), s)
        check("values are kept", before < int(tool("cell", n_cell)) < before + 100, (before, tool("cell", n_cell)))
        check("no cycle missed", s["missed"] - m0 <= 1, s["missed"] - m0)
        with open(D + "/applied.img", "r+b") as f:
            f.seek(200)
            f.write(b"\xff\xff")
        check("damaged program refused", "checksum" in cmd("apply"), "")
        check("and the old one goes on", status()["state"] == 1 and do() & 2, status())
        build(main_src, [V("n", "DINT")], G, outputs={"hold": [False, True, False, False]})
        cmd("apply")

        print("  crashes")
        os.kill(worker(p), signal.SIGSTOP)               # freeze so that the moment after the kill can be seen
        w = worker(p)
        os.kill(w, signal.SIGKILL)
        check("crash: outputs safe at once", wait(lambda: do() == 2, 1), do())
        check("crash: runs again", wait(lambda: status()["state"] == 1 and do() == 3, 3), (status(), do()))
        kill_worker(p)
        check("second crash: runs again", wait(lambda: status()["state"] == 1, 3), status())
        kill_worker(p, signal.SIGSEGV)
        check("third crash in a minute: FAULT", wait(lambda: status()["state"] == 2 and status()["fault"] == 4, 3), status())
        check("outputs safe in FAULT", wait(lambda: do() & 1 == 0), do())
        check("run refused in FAULT", "reset" in cmd("run"), "")
        check("reset", cmd("reset") == "ok" and status()["state"] == 0 and status()["fault"] == 0, status())
        check("run after reset", cmd("run") == "ok", "")

        print("  program faults")
        build("a[i] := 1; i := i + 1; io.do1 := TRUE;", [V("a", "INT[4]"), V("i", "INT")])
        cmd("apply")
        check("index fault", wait(lambda: status()["state"] == 2 and status()["fault"] == 1), status())
        s = status()
        check("fault names program and line", s["prog"] == "P_ST" and s["line"] == 1, s)
        check("outputs off in FAULT", wait(lambda: do() == 0), do())
        cmd("reset")
        build("WHILE TRUE DO n := 1; END_WHILE;", [V("n", "INT")])
        cmd("apply")
        cmd("run")
        check("endless loop fault", wait(lambda: status()["state"] == 2 and status()["fault"] == 2), status())
        check("the scan goes round", status()["cycles"] > 0 and wait(lambda: True), "")
        cmd("reset")
        build("n := 5 / z;", [V("n", "INT"), V("z", "INT")])
        cmd("apply")
        cmd("run")
        time.sleep(0.1)
        check("division by zero only counts", status()["state"] == 1 and status()["math"] > 3, status())
        check("clear statistics", cmd("clearstats") == "ok" and wait(lambda: status()["math"] < 10), status())
        cmd("stop")

        print("  restart")
        build(main_src, [V("n", "DINT")], G)
        cmd("apply")
        cmd("run")
        time.sleep(0.3)
        c1 = float(tool("get", "plc.count").split()[0])
        p.terminate()
        check("clean stop", p.wait(8) == 0, "")
        check("outputs off after stop", do() == 0, do())
        p = start()
        check("back in RUN after a restart", wait(lambda: status()["state"] == 1), status())
        check("retained over a restart", wait(lambda: float(tool("get", "plc.count").split()[0]) > c1), (c1, tool("get", "plc.count")))
        cmd("stop")
        p.terminate()
        p.wait(8)
        p = start()
        time.sleep(0.2)
        check("stays stopped if it was stopped", status()["state"] == 0, status())
        os.kill(p.pid, signal.SIGKILL)                   # supervisor gone: worker must not go on alone
        p.wait()
        time.sleep(0.3)
        c = status()["cycles"]
        time.sleep(0.2)
        check("worker ends with its supervisor", status()["cycles"] == c, "")
        p = start()
        check("starts again after that", status()["cycles"] > 2, status())
    finally:
        p.terminate()
        try:
            p.wait(8)
        except subprocess.TimeoutExpired:
            p.kill()
        for n in ("/dev/shm/plc_rt_test", "/dev/shm/mdcu_plctest"):
            if os.path.exists(n):
                os.unlink(n)
    print(f"{total - fails}/{total}" + ("  ALL PASS" if not fails else f"  {fails} FAILED"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
