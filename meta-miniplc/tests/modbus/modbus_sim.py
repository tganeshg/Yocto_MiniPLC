#!/usr/bin/env python3
"""
Modbus TCP device simulator. Pure standard library.

Used by run_modbus_test.py, which makes it misbehave (see Sim's attributes), and
by hand:  python3 modbus_sim.py --live      demo device, moving values, port 5020
"""
import argparse
import math
import socket
import struct
import threading
import time


class Unit:
    def __init__(self):
        self.coils, self.discrete, self.input, self.holding = {}, {}, {}, {}

    def put(self, addr, words, table="holding"):
        for i, w in enumerate(words):
            getattr(self, table)[addr + i] = w & 0xFFFF


class Sim:
    def __init__(self, port):
        self.port = port
        self.units = {1: Unit()}
        self.silent = set()       # units that never answer
        self.gateway = set()      # units for which a gateway answers exception 0x0B
        self.blackhole = False    # accept connections, answer nobody
        self.close_after = False  # close the connection after every answer
        self.garbage = None       # None | "bytes" | "tid" | "late"
        self.log = []             # (time, unit, function, address)
        self._srv = None
        self._conns = set()
        self._lock = threading.Lock()

    def start(self):
        s = socket.socket()
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind(("0.0.0.0", self.port))
        s.listen(8)
        self._srv = s
        threading.Thread(target=self._accept, args=(s,), daemon=True).start()

    def stop(self):
        if self._srv:
            try:
                self._srv.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            self._srv.close()
            self._srv = None
        with self._lock:
            for c in list(self._conns):
                try:
                    c.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass

    def _accept(self, s):
        while True:
            try:
                c, _ = s.accept()
            except OSError:
                return
            with self._lock:
                self._conns.add(c)
            threading.Thread(target=self._serve, args=(c,), daemon=True).start()

    @staticmethod
    def _read(c, n):
        b = b""
        while len(b) < n:
            x = c.recv(n - len(b))
            if not x:
                raise OSError("closed")
            b += x
        return b

    def _serve(self, c):
        try:
            while True:
                tid, _, length, unit = struct.unpack(">HHHB", self._read(c, 7))
                pdu = self._read(c, length - 1)
                fc, addr, n = struct.unpack(">BHH", pdu[:5])
                self.log.append((time.time(), unit, fc, addr))
                if self.blackhole or unit in self.silent:
                    continue
                out = self._answer(unit, fc, addr, n)
                if self.garbage == "bytes":
                    c.sendall(bytes((i * 37) & 0xFF for i in range(60)))
                    continue
                if self.garbage == "tid":
                    tid = (tid + 1) & 0xFFFF
                if self.garbage == "late":          # answer after the client gave up
                    time.sleep(2.6)
                c.sendall(struct.pack(">HHHB", tid, 0, len(out) + 1, unit) + out)
                if self.close_after:
                    return
        except (OSError, struct.error):
            pass
        finally:
            with self._lock:
                self._conns.discard(c)
            c.close()

    def _answer(self, unit, fc, addr, n):
        if unit in self.gateway or unit not in self.units:
            return struct.pack(">BB", fc | 0x80, 0x0B)
        u = self.units[unit]
        table = {1: u.coils, 2: u.discrete, 3: u.holding, 4: u.input}.get(fc)
        if table is None:
            return struct.pack(">BB", fc | 0x80, 0x01)
        if any(addr + i not in table for i in range(n)):
            return struct.pack(">BB", fc | 0x80, 0x02)
        vals = [table[addr + i] for i in range(n)]
        if fc in (1, 2):
            b = bytearray((n + 7) // 8)
            for i, v in enumerate(vals):
                if v:
                    b[i // 8] |= 1 << (i % 8)
            return struct.pack(">BB", fc, len(b)) + bytes(b)
        return struct.pack(">BB", fc, 2 * n) + struct.pack(f">{n}H", *vals)


def words(value, fmt, order="ABCD"):
    """A value as device registers. fmt: struct letter; order as in the web page."""
    b = struct.pack(">" + fmt, value)
    w = [b[i:i + 2] for i in range(0, len(b), 2)]
    if order in ("CDAB", "DCBA"):
        w.reverse()
    if order in ("BADC", "DCBA"):
        w = [x[::-1] for x in w]
    return [int.from_bytes(x, "big") for x in w]


def text(s, regs):
    b = s.encode().ljust(regs * 2, b"\0")
    return [int.from_bytes(b[i:i + 2], "big") for i in range(0, regs * 2, 2)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=5020)
    ap.add_argument("--live", action="store_true", help="moving values")
    a = ap.parse_args()
    sim = Sim(a.port)
    u = sim.units[1]
    sim.start()
    print(f"Modbus TCP device on :{a.port}, unit 1\n"
          "  holding 0   uint16   temperature x10\n"
          "  holding 10  float32  flow (ABCD)\n"
          "  holding 20  uint32   counter (ABCD)\n"
          "  coil 0      pump     coil 1  alarm", flush=True)
    t0 = time.time()
    while True:
        t = time.time() - t0 if a.live else 0.0
        temp = 25 + 5 * math.sin(t / 10)
        u.put(0, [round(temp * 10)])
        u.put(10, words(12.5 + 2 * math.sin(t / 4), "f"))
        u.put(20, words(int(t) + 100000, "I"))
        u.coils.update({0: int(t / 5) % 2, 1: temp > 29})
        time.sleep(0.5)


if __name__ == "__main__":
    main()
