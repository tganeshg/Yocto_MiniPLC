"""
Shared seed data for the DLMS/COSEM test harness (no third-party deps).

dlms_sim.py serves these objects; dlms_selfcheck.py and run_phase2_test.py
assert against them.  Values are plain integers so the Pi-side log line is
unambiguous when a real read succeeds.

Each entry: (OBIS logical name, short label, value, scaler, unit name)
"""

PORT_DEFAULT = 4059        # IANA DLMS/TCP port
SERVER_ADDRESS = 1         # WRAPPER logical-device address
CLIENT_PUBLIC = 16         # public client, no authentication
CLIENT_LOW = 32            # management client, LOW (password) authentication
PASSWORD_DEFAULT = "12345678"

LOGICAL_DEVICE_NAME = "FLEXIDON-SIM-0001"          # 0.0.42.0.0.255 (Data)

# OBIS, label, value, scaler, Gurux Unit enum member name
REGISTERS = [
    ("1.0.1.8.0.255",  "E_IMP",  1234567, 0,  "ACTIVE_ENERGY"),   # Wh
    ("1.0.1.7.0.255",  "P_IMP",     1500, 0,  "ACTIVE_POWER"),    # W
    ("1.0.32.7.0.255", "U_L1",      2301, -1, "VOLTAGE"),         # 230.1 V
    ("1.0.31.7.0.255", "I_L1",      1234, -2, "CURRENT"),         # 12.34 A
    ("1.0.14.7.0.255", "FREQ",      5002, -2, "FREQUENCY"),       # 50.02 Hz
]

# Static so reads are deterministic: 2026-01-01 12:00:00
CLOCK_OBIS = "0.0.1.0.0.255"
CLOCK_ISO = "2026-01-01T12:00:00"

# How the HMI mirrors each register into the pool: (dataType, pool address).
# Must match host/dlms_host_test.c.  Pool layout is the pool's native one
# (low word first), readable with mdcu_get_u32() etc.
POOL = {
    "E_IMP": ("uint32", 6100),
    "P_IMP": ("uint32", 6102),
    "U_L1":  ("uint16", 6104),
    "I_L1":  ("uint16", 6105),
    "FREQ":  ("uint16", 6106),
}

CONFIG_PATH = "/etc/plc/dlms_master.json"   # read by the HMI on start


def master_config(host_ip, port=PORT_DEFAULT, client=CLIENT_PUBLIC):
    """The /etc/plc/dlms_master.json the HMI is configured with in tests."""
    return {
        "connection": {
            "enabled": True, "ip": host_ip, "port": port,
            "clientAddress": client, "serverAddress": SERVER_ADDRESS,
            "authentication": "none", "pollMs": 1000,
        },
        "reads": [
            {"name": label, "enabled": True, "obis": obis,
             "objectType": "register", "attribute": 2,
             "dataType": POOL[label][0], "multiplier": 10.0 ** scaler,
             "poolAddress": POOL[label][1]}
            for obis, label, _value, scaler, _unit in REGISTERS
        ],
    }


# Lines the HMI must log (stdout -> /var/log/miniplc-hmi.log) after the first
# good poll of an association.  Raw, unscaled values.
CONNECT_LINE_FMT = "[DLMS] Connected to {host}:{port} client={client} server={server}"
READ_LINES = [f"[DLMS] read {label} {obis} = {value}"
              for obis, label, value, _scaler, _unit in REGISTERS]
METER_ID_LINE = f'[DLMS] meter id "{LOGICAL_DEVICE_NAME}"'
