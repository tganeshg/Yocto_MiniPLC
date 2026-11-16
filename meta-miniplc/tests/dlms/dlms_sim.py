#!/usr/bin/env python3
"""
DLMS/COSEM meter (server) simulator used by run_phase2_test.py.

Serves a small, fixed set of COSEM objects (see dlms_seed.py) over DLMS/TCP
(WRAPPER, IEC 62056-47) using Logical Name referencing.  Accepts the public
client (16, no authentication) and the management client (32, LOW
authentication, password from --password).  Ciphering and HIGH
authentication are not simulated.

Dependencies (host): gurux-dlms (pure Python, no further deps)
    pip install --user --break-system-packages gurux-dlms
  or run it from an unpacked wheel:
    PYTHONPATH=/path/to/unpacked python3 dlms_sim.py

NOTE: gurux-dlms 1.0.203's GXDLMSServer calls sr.setReply()/getConnectionInfo()/
getCount()/setCount(), which its own GXServerReply class does not define
(_Reply below supplies them), and initialize() calls objectList.append() with
a whole collection (worked around in _build_objects).
"""
import argparse
import datetime
import math
import socketserver
import sys
import threading
import time

from gurux_dlms import GXDateTime, GXDLMSConnectionEventArgs, GXServerReply
from gurux_dlms import GXUInt16, GXUInt32
from gurux_dlms.enums import (AccessMode, Authentication, InterfaceType,
                              MethodAccessMode, SourceDiagnostic, Unit)
from gurux_dlms.objects import (GXDLMSAssociationLogicalName, GXDLMSClock,
                                GXDLMSData, GXDLMSRegister)
from gurux_dlms.secure import GXDLMSSecureServer

import dlms_seed as seed


class _Reply(GXServerReply):
    """GXServerReply + the accessors the server code expects."""

    def setReply(self, value):
        if value:
            self.reply.append(bytes(value))

    def getConnectionInfo(self):
        return self.connectionInfo

    def getCount(self):
        return self.count

    def setCount(self, value):
        self.count = value


class SimMeter(GXDLMSSecureServer):
    def __init__(self, password, log):
        super().__init__(True, InterfaceType.WRAPPER)
        self.password = password
        self.log = log
        self._build_objects()
        self.initialize()

    # ---- COSEM object table -------------------------------------------
    def _build_objects(self):
        assoc = GXDLMSAssociationLogicalName()
        assoc.secret = self.password.encode()
        self.items.append(assoc)

        ldn = GXDLMSData("0.0.42.0.0.255")
        ldn.value = seed.LOGICAL_DEVICE_NAME
        self.items.append(ldn)

        clock = GXDLMSClock(seed.CLOCK_OBIS)
        clock.time = GXDateTime(datetime.datetime.fromisoformat(seed.CLOCK_ISO))
        self.items.append(clock)

        for obis, _label, value, scaler, unit in seed.REGISTERS:
            reg = GXDLMSRegister(obis)
            # typed ints so the wire type is stable (u32 for energy/power,
            # u16 for voltage/current/frequency)
            reg.value = GXUInt32(value) if value > 0xFFFF else GXUInt16(value)
            # gurux-dlms stores the multiplier (1, 0.1, 0.01) and converts it
            # to the on-wire exponent itself (floor(log10(multiplier))).
            reg.scaler = 10.0 ** scaler
            reg.unit = Unit[unit]
            self.items.append(reg)

        # gurux-dlms 1.0.203's initialize() does objectList.append(self.items),
        # which GXDLMSObjectCollection.append() rejects.  Pre-fill the
        # association's object list so initialize() skips that branch.
        for obj in list(self.items):
            assoc.objectList.append(obj)

    # ---- shims for methods gurux-dlms 1.0.203's command handlers call on
    # the server but GXDLMSServer does not define --------------------------
    def getTransaction(self):
        return self.transaction

    def setTransaction(self, value):
        self.transaction = value

    def notifyRead(self):
        pass

    def notifyConnected(self, *args):
        pass

    # ---- GXDLMSServer callbacks ---------------------------------------
    def isTarget(self, serverAddress, clientAddress):
        if serverAddress != seed.SERVER_ADDRESS:
            return False
        if clientAddress not in (seed.CLIENT_PUBLIC, seed.CLIENT_LOW):
            return False
        self.settings.serverAddress = serverAddress
        self.settings.clientAddress = clientAddress
        return True

    def onValidateAuthentication(self, authentication, password):
        if authentication == Authentication.NONE:
            return SourceDiagnostic.NONE
        if authentication == Authentication.LOW:
            ok = bytes(password or b"") == self.password.encode()
            return SourceDiagnostic.NONE if ok else SourceDiagnostic.AUTHENTICATION_FAILURE
        return SourceDiagnostic.AUTHENTICATION_MECHANISM_NAME_NOT_RECOGNISED

    def onGetAttributeAccess(self, arg):
        return AccessMode.READ

    def onGetMethodAccess(self, arg):
        return MethodAccessMode.NO_ACCESS

    def onConnected(self, connectionInfo):
        self.log(f"association opened (client={self.settings.clientAddress})")

    def onDisconnected(self, connectionInfo):
        self.log("association released")

    def onInvalidConnection(self, connectionInfo):
        self.log("association rejected")

    # The remaining callbacks are abstract in the base class; nothing to do.
    # *args because 1.0.203's handlers sometimes call them with no argument.
    def onPreGet(self, *args): pass
    def onPostGet(self, *args): pass
    def onFindObject(self, *args): return None
    def onPreRead(self, *args): pass
    def onPostRead(self, *args): pass
    def onPreWrite(self, *args): pass
    def onPostWrite(self, *args): pass
    def onPreAction(self, *args): pass
    def onPostAction(self, *args): pass


# ---- --live mode: values that move, for demos -------------------------------
# Energy runs 60x real time so the counter visibly climbs; the rest wander
# around the seed values.  Deterministic (default) mode is what the tests use.
_METERS = set()
_METERS_LOCK = threading.Lock()
_LIVE_E = float(seed.REGISTERS[0][2])


def _live_values(t):
    """(E_IMP Wh, P_IMP W, U_L1 0.1V, I_L1 0.01A, FREQ 0.01Hz) at time t."""
    global _LIVE_E
    p = 1500 + 400 * math.sin(t / 7.0) + 60 * math.sin(t / 1.3)
    _LIVE_E += p / 3600.0 * 60.0          # Wh per second at 60x
    u = 2301 + 9 * math.sin(t / 11.0)
    i = p / (u / 10.0) * 100.0
    f = 5000 + 4 * math.sin(t / 5.0)
    return round(_LIVE_E), round(p), round(u), round(i), round(f)


def live_loop():
    obis = [r[0] for r in seed.REGISTERS]     # E_IMP, P_IMP, U_L1, I_L1, FREQ
    while True:
        vals = _live_values(time.time())
        with _METERS_LOCK:
            for meter in list(_METERS):
                for o, v in zip(obis, vals):
                    for item in meter.items:
                        if getattr(item, "logicalName", None) == o:
                            item.value = GXUInt32(v) if v > 0xFFFF else GXUInt16(v)
        time.sleep(1.0)


class Handler(socketserver.BaseRequestHandler):
    def handle(self):
        peer = "%s:%d" % self.client_address
        log = lambda m: print(f"[SIM] {peer} {m}", flush=True)
        log("connected")
        meter = SimMeter(self.server.password, log)
        with _METERS_LOCK:
            _METERS.add(meter)
        info = GXDLMSConnectionEventArgs()
        while True:
            try:
                data = self.request.recv(4096)
            except OSError:
                break
            if not data:
                break
            sr = _Reply(data)
            sr.connectionInfo = info
            try:
                meter.handleRequest(sr)
            except Exception as e:  # keep serving other connections
                log(f"handleRequest error: {e!r}")
                break
            for frame in sr.reply:
                self.request.sendall(frame)
        with _METERS_LOCK:
            _METERS.discard(meter)
        log("closed")


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main() -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--host", default="0.0.0.0")
    p.add_argument("--port", type=int, default=seed.PORT_DEFAULT)
    p.add_argument("--password", default=seed.PASSWORD_DEFAULT)
    p.add_argument("--live", action="store_true",
                   help="make the readings move (energy at 60x real time) for demos")
    args = p.parse_args()

    srv = Server((args.host, args.port), Handler)
    srv.password = args.password
    print(f"[SIM] DLMS/TCP meter listening on {args.host}:{args.port} "
          f"server={seed.SERVER_ADDRESS} clients=16(none),32(low)", flush=True)
    for obis, label, value, scaler, unit in seed.REGISTERS:
        print(f"[SIM]   {obis:<15} {label:<6} = {value} (scaler {scaler}, {unit})",
              flush=True)
    if args.live:
        threading.Thread(target=live_loop, daemon=True).start()
        print("[SIM] --live: readings change every second (energy at 60x)", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("[SIM] shutdown", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
