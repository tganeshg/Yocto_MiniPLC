# meta-miniplc / tests

Out-of-band integration tests for the FlexiDon iX HMI (`miniplc-hmi`).
These run on the **dev
host**, drive the Pi over SSH (LAN) and the serial console (USB-UART on
`/dev/ttyUSB0`), and exercise the on-device binaries against synthetic
peers that the host runs locally.

| Folder | What it tests | How |
|--------|---------------|-----|
| `modbus/` | Phase 1 — Modbus TCP master in `miniplc-hmi` | Spins a pymodbus TCP slave on the host, writes `/tmp/modbus_config.txt` on the Pi pointing at the host, restarts the HMI, scrapes `/var/log/miniplc-hmi.log` for connect + read success. |
| `dlms/` | Phase 2 — DLMS/COSEM master in `dlms-poller` (`dlms_master.c` + Gurux bridge) | **Host, no Pi:** `run_host_test.sh` compiles the real poller + bridge + Gurux natively and runs it against `dlms_sim.py` (public client, LOW auth right/wrong password, closed port), checking the values land in the register pool. `dlms_selfcheck.py` checks the simulator itself with a stock Gurux client. **On the Pi:** `run_phase2_test.py` (passes on the Pi, 2026-11-16) writes `/etc/plc/dlms_master.json`, restarts `dlms-poller` and checks `/var/log/dlms-poller.log`. `run_phase3_api_test.py` exercises the DLMS REST endpoints on the Pi (validation, write-only password, file mode, status); it needs no simulator. `run_fault_test.py` injects failures on the Pi (hung / crashed / stopped poller, lost meter) and checks the status and that the HMI and firmware keep running. `run_tags_test.py` follows values from the meter to `/api/tags/values` and checks that nothing untrustworthy is shown as good (refused object, wrong type, meter gone, poller hung / killed, changed OBIS code, firmware restart). `python3 dlms_sim.py --live` runs a long-lived simulator whose values move, for demos. |
| `pool/` | `libmdcu-pool` locking (`pool_lock_test.c`) and tags (`tag_test.c`) | `run_pool_test.sh` runs it on the PC; with `PI_IP` set also cross-compiled on the Pi. Several writers, writers killed or frozen mid-write, processes racing to create the pool; tag validation, types, quality, age, republishing, killed drivers and publisher. Own shared-memory segments, so running services are not touched. |
| `tags/` | Tag registry and REST in `plc-firmware` | `run_tags_api_test.py` on the Pi: tags from settings, names, what a save refuses, live values and quality (`tag_poke` plays the driver), user edits, firmware restart, hand-edited and damaged files. Restores the settings. Needs `bitbake libmdcu-pool` once for the cross compiler. |

DLMS host deps: `gcc`, and `pip install --user --break-system-packages gurux-dlms`
(pure Python, for the simulator). `run_host_test.sh` takes the Gurux C sources
from the tree BitBake fetched for the `gurux-dlms` recipe (`bitbake gurux-dlms`
once, or set `GURUX_SRC`). gurux-dlms 1.0.203's Python server needs several
workarounds (listed at the top of `dlms_sim.py`); re-check them when bumping it.

> **Stale:** `modbus/run_phase1_test.py` still writes `/tmp/modbus_config.txt`
> and looks for a `[MODBUS] self-test OK` line. The Modbus master has since
> moved to `/etc/plc/modbus_master.json` (see `modbus.c`), so that test no
> longer matches the code.

Also: `settings/run_timezone_test.py` checks the time zone REST endpoints on the
Pi (zone list, rejection of bad/traversal names, applying a zone and the OS
actually using it); it restores the original zone.

## Conventions

- Tests assume the Pi is reachable at `10.42.0.252` (NetworkManager shared
  link, host = `10.42.0.1`).  Override with the env vars `PI_IP` and `HOST_IP`
  (e.g. `PI_IP=192.168.137.183 HOST_IP=192.168.137.10`).
- SSH is passwordless `root` via the key Yocto's `rpi-test-image` accepts
  by default.
- Serial console at `/dev/ttyUSB0` @ 115200 (override with `PI_SERIAL`).
- Test scripts are self-contained — pure Python 3 + the host packages
  named in each script's docstring.
