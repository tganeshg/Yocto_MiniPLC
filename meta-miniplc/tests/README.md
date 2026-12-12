# meta-miniplc / tests

Out-of-band integration tests for the FlexiDon iX HMI (`miniplc-hmi`).
These run on the **dev
host**, drive the Pi over SSH (LAN) and the serial console (USB-UART on
`/dev/ttyUSB0`), and exercise the on-device binaries against synthetic
peers that the host runs locally.

| Folder | What it tests | How |
|--------|---------------|-----|
| `modbus/` | Modbus master (`modbus-poller`), end to end on the Pi | `run_modbus_test.py`: every data type and byte order, refused addresses, silent and gateway units, poll rate, device off / closing / garbling / never answering, HMI not held up, poller hung / crashed / killed / stopped, changed settings. `modbus_sim.py` is the device (pure standard library; `--live` for demos). Modbus TCP only, RTU is untested. |
| `dlms/` | Phase 2 — DLMS/COSEM master in `dlms-poller` (`dlms_master.c` + Gurux bridge) | **Host, no Pi:** `run_host_test.sh` compiles the real poller + bridge + Gurux natively and runs it against `dlms_sim.py` (public client, LOW auth right/wrong password, closed port), checking the values land in the register pool. `dlms_selfcheck.py` checks the simulator itself with a stock Gurux client. **On the Pi:** `run_phase2_test.py` (passes on the Pi, 2026-11-16) writes `/etc/plc/dlms_master.json`, restarts `dlms-poller` and checks `/var/log/dlms-poller.log`. `run_phase3_api_test.py` exercises the DLMS REST endpoints on the Pi (validation, write-only password, file mode, status); it needs no simulator. `run_fault_test.py` injects failures on the Pi (hung / crashed / stopped poller, lost meter) and checks the status and that the HMI and firmware keep running. `run_tags_test.py` follows values from the meter to `/api/tags/values` and checks that nothing untrustworthy is shown as good (refused object, wrong type, meter gone, poller hung / killed, changed OBIS code, firmware restart). `python3 dlms_sim.py --live` runs a long-lived simulator whose values move, for demos. |
| `pool/` | `libmdcu-pool` locking (`pool_lock_test.c`) and tags (`tag_test.c`) | `run_pool_test.sh` runs it on the PC; with `PI_IP` set also cross-compiled on the Pi. Several writers, writers killed or frozen mid-write, processes racing to create the pool; tag validation, types, quality, age, republishing, killed drivers and publisher. Own shared-memory segments, so running services are not touched. |
| `tags/` | Tag registry and REST in `plc-firmware` | `run_tags_api_test.py` on the Pi: tags from settings, names, what a save refuses, live values and quality (`tag_poke` plays the driver), user edits, firmware restart, hand-edited and damaged files. Restores the settings. Needs `bitbake libmdcu-pool` once for the cross compiler. |
| `plc/` | PLC: language, runtime, REST, timing | **PC only:** `run_host_test.sh` (270 language checks incl. random damaged projects under sanitizers, damaged program images, runtime states, crashes and retained values with files instead of GPIO). **On the Pi:** `run_plc_api_test.py` (REST, apply, versions, faults, a Modbus value switching an output; drives io.do1 and io.do2), `run_jitter_test.py` (constant cycle under CPU, SD, process, web, REST and ping load; `--runtime` for the real runtime). |
| `hmi/` | Touchscreen app | `build_shot.sh DIR` builds `hmi_shot`: the real `menu.c` and LVGL drawn into pictures on the PC, no panel. Run it inside `mqtt/host/stack.sh` (as `DIR/extra.sh`) to see live MQTT states. |
| `mqtt/` | MQTT publisher (design 03) | `broker.sh` runs the test broker on the PC (Mosquitto built as `mosquitto-native` from the Yocto tree, port 1884, anonymous). Step 0: `mqtt-publisher --hello <PC IP> 1884` on the Pi publishes one retained status message. **PC only:** `run_host_test.sh` checks the settings parser (every field and limit, secrets left out) and when rules fire (periods, edges, range limits, hysteresis, bad values, start, once per second), under sanitizers, then the real `mqtt-publisher` against the test broker with a test pool (`pool_tool` plays the drivers): status and last will, meta, all four methods, quality, the once-per-second limit, a republished tag table, a killed worker, a clean stop. Sparkplug B (design 04): `spb_encode_test` checks the protobuf encoder against byte strings worked out by hand and the NCMD reader, `spb_check.py` decodes its output with `spb_decode.py` (a separate decoder, standard library only) and feeds the reader 3000 random payloads. Then TLS (`tls_test.py`, certificates made with openssl): own CA, wrong CA, the system store, checking off, wrong host name, client certificate required, wrong key, certificate without key, TLS against a plain port; each reason in words. Then broker outages (`outage_test.py` with `link_tool`): stopped for 100 and 1500 messages, killed in mid-backlog, never answering; order, no loss up to 1024, exact drop count. Then Sparkplug (`spb_test.py`): births, by exception, rebirth, will, outage, primary host, and JSON next to it on another broker. Last `stack_test.py`: the real plc-firmware, init scripts and both services in a sandbox (`host/stack.sh`, needs `bwrap` and port 5080 free), JSON and Sparkplug B each with its own broker over REST; a save of one leaves the other's process, connection and waiting messages alone. Needs `bitbake mosquitto-native` once. Takes about 8 minutes. `run_mqtt_api_test.py`: settings REST and the installed publisher on the Pi, with a test broker on the PC (port 1885, TLS on 8885 and 8886 with a client certificate): refused uploads, CA, wrong CA, client certificate, files removed; Sparkplug B at the same time with its own broker port and CA; puts the settings of both back. `run_mqtt_test.py`: end to end on the Pi, the Modbus simulator (port 5021) and a PLC program drive all four methods to a broker on the PC (port 1886); broker stopped during events (in order, no seq gap, nothing twice), Modbus device gone, publisher worker killed, PLC cycle on time. Saves and restores all of `/etc/plc`. |
| `web/` | How tags are shown (`web/src/domain/tags.js`); the ladder editor drawn with every selection | `node tags_domain_test.mjs`, `node plc_ladder_test.mjs` (needs `npm ci` in `recipes-miniplc/web`); no device. |

DLMS host deps: `gcc`, and `pip install --user --break-system-packages gurux-dlms`
(pure Python, for the simulator). `run_host_test.sh` takes the Gurux C sources
from the tree BitBake fetched for the `gurux-dlms` recipe (`bitbake gurux-dlms`
once, or set `GURUX_SRC`). gurux-dlms 1.0.203's Python server needs several
workarounds (listed at the top of `dlms_sim.py`); re-check them when bumping it.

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
