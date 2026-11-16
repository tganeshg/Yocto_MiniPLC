#!/usr/bin/env python3
"""
Host-only sanity check: run a stock gurux-dlms *client* against dlms_sim.py.

Purpose: prove the simulator speaks valid DLMS/TCP (WRAPPER, LN) before the
Pi-side master exists, and give a known-good reference when debugging
dlms.c.  No Pi, SSH or serial needed.

    python3 dlms_sim.py &            # in one terminal
    python3 dlms_selfcheck.py        # in another  (or: --start-sim)

Checks: public association (client 16), LOW association (client 32) with
the right and a wrong password, then reads every seeded object and compares
with dlms_seed.py.  Exit 0 on full pass.
"""
import argparse
import os
import signal
import socket
import subprocess
import sys
import time
from pathlib import Path

from gurux_dlms import GXByteBuffer, GXDLMSClient, GXReplyData
from gurux_dlms.enums import Authentication, InterfaceType
from gurux_dlms.objects import GXDLMSClock, GXDLMSData, GXDLMSRegister

import dlms_seed as seed


def exchange(sock, client, frames):
    """Send request frame(s); return the completed GXReplyData."""
    rd = GXReplyData()
    if frames is None:
        return rd
    if isinstance(frames, (bytes, bytearray)):
        frames = [frames]
    for frame in frames:
        rd.clear()
        sock.sendall(bytes(frame))
        buf = GXByteBuffer()
        while True:
            chunk = sock.recv(4096)
            if not chunk:
                raise ConnectionError("server closed connection")
            buf.set(chunk)
            if client.getData(buf, rd):
                break
        while rd.isMoreData():           # block transfer
            nxt = client.receiverReady(rd.moreData)
            sock.sendall(bytes(nxt))
            buf = GXByteBuffer()
            while True:
                buf.set(sock.recv(4096))
                if client.getData(buf, rd):
                    break
    return rd


def associate(host, port, client_addr, auth, password):
    sock = socket.create_connection((host, port), timeout=5)
    client = GXDLMSClient(True, client_addr, seed.SERVER_ADDRESS, auth,
                          password, InterfaceType.WRAPPER)
    rd = exchange(sock, client, client.aarqRequest())
    client.parseAareResponse(rd.data)
    return sock, client


def read_attr(sock, client, obj, index):
    rd = exchange(sock, client, client.read(obj, index))
    client.updateValue(obj, index, rd.value)
    return rd.value


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=seed.PORT_DEFAULT)
    ap.add_argument("--start-sim", action="store_true",
                    help="spawn dlms_sim.py for the duration of the check")
    args = ap.parse_args()

    sim = None
    if args.start_sim:
        sim = subprocess.Popen(
            [sys.executable, str(Path(__file__).with_name("dlms_sim.py")),
             "--port", str(args.port)],
            stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT,
            preexec_fn=os.setsid)
        time.sleep(1.0)

    fails = 0

    def check(name, ok, detail=""):
        nonlocal fails
        print(f"  {'PASS' if ok else 'FAIL'}  {name}" + (f"  [{detail}]" if detail else ""))
        fails += 0 if ok else 1

    try:
        print("== public association (client 16, no auth)")
        sock, client = associate(args.host, args.port, seed.CLIENT_PUBLIC,
                                 Authentication.NONE, None)
        check("AARE accepted", True)

        ldn = GXDLMSData("0.0.42.0.0.255")
        v = read_attr(sock, client, ldn, 2)
        check("logical device name", str(v) == seed.LOGICAL_DEVICE_NAME, repr(v))

        # Clock (attr 2) arrives as the 12-byte COSEM date-time octet string:
        #   year(2) month day dow hour min sec hundredths deviation(2) status
        clk = GXDLMSClock(seed.CLOCK_OBIS)
        raw = bytes(exchange(sock, client, client.read(clk, 2)).value)
        year, month, day = int.from_bytes(raw[0:2], "big"), raw[2], raw[3]
        hour, minute, second = raw[5], raw[6], raw[7]
        got = f"{year:04d}-{month:02d}-{day:02d}T{hour:02d}:{minute:02d}:{second:02d}"
        check("clock", got == seed.CLOCK_ISO, got)

        for obis, label, value, scaler, _unit in seed.REGISTERS:
            reg = GXDLMSRegister(obis)
            v = read_attr(sock, client, reg, 2)
            check(f"{label} {obis} value", int(v) == value, f"{v}")
            sc = exchange(sock, client, client.read(reg, 3)).value  # [scaler, unit]
            check(f"{label} {obis} scaler", int(sc[0]) == scaler, f"{sc[0]}")

        exchange(sock, client, client.releaseRequest())
        sock.close()

        print("== LOW association, correct password (client 32)")
        try:
            sock, client = associate(args.host, args.port, seed.CLIENT_LOW,
                                     Authentication.LOW, seed.PASSWORD_DEFAULT)
            check("AARE accepted", True)
            sock.close()
        except Exception as e:
            check("AARE accepted", False, repr(e))

        print("== LOW association, wrong password (client 32)")
        try:
            sock, client = associate(args.host, args.port, seed.CLIENT_LOW,
                                     Authentication.LOW, "wrong-password")
            check("AARE rejected", False, "association was accepted")
            sock.close()
        except Exception as e:
            check("AARE rejected", True, type(e).__name__)
    finally:
        if sim is not None:
            try:
                os.killpg(os.getpgid(sim.pid), signal.SIGTERM)
            except Exception:
                pass

    print(f"\n{'ALL PASS' if fails == 0 else str(fails) + ' FAILED'}")
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
