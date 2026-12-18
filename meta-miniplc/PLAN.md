# FlexiDon iX — Implementation Plan

> Living plan for **FlexiDon iX** (Flexible Data Collector & Controller) —
> the smart industrial HMI / mini-PLC / Data Concentrator Unit product
> built on Raspberry Pi B+ Rev 1 (ARM1176JZF-S, 512 MB RAM) with a 5"/7"
> capacitive touchscreen.  (`MDCU` / `MiniHMI` / `MiniPLC` are legacy
> codenames still used in recipe/package names.)  This document tracks
> scope and progress; the source of truth for code is this layer
> (`meta-miniplc`).

---

## Components

| Component | Location in this layer | Role |
|-----------|------------------------|------|
| **Register Pool** (`libmdcu-pool`) | `recipes-miniplc/libmdcu-pool/` | Shared 50k×16-bit pool — single source of truth |
| **LVGL HMI** (`miniplc-hmi`) | `recipes-miniplc/miniplc-hmi/files/` | Local touchscreen UI |
| **PLC Firmware** (`plc-firmware`) | `recipes-miniplc/plc-firmware-src/` | REST API, tag registry, PLC projects |
| **PLC runtime** (`plc-runtime`) | `recipes-miniplc/plc-runtime/` | Real-time scan, GPIO, LD/ST compiler |
| **DLMS poller** (`dlms-poller`) | `recipes-miniplc/dlms-poller/` + `dlms-common/` | Standalone DLMS/COSEM client; only Gurux-linked binary |
| **MQTT publisher** (`mqtt-publisher`) | `recipes-miniplc/mqtt-publisher/` + `mqtt-common/` | Publishes tags and registers to a broker as JSON; only libmosquitto-linked binary |
| **Web UI** (`mini-plc-web`) | `recipes-miniplc/web/` (source) → `mini-plc-web/` (recipe) | Browser-based dashboard / PLC programmer |

**Protocol role on the RPi:** CLIENT / MASTER for all industrial protocols
(polls field devices).  Priority order: Modbus TCP first, then DLMS/COSEM.

---

## Architecture

```
Browser (port 80)
  └─ nginx
       ├─ /api/*  →  plc-firmware (civetweb :5080)
       │               ├─ Register Pool (libmdcu-pool, 50k×16-bit)
       │               │     ├─ GET /api/regs?start=&count=   (bulk read)   ✅
       │               │     └─ GET /api/regmap               (metadata)    ✅
       │               ├─ PLC projects (/api/plc/*) → plc-compiler, plc-runtime  ✅
       │               └─ Config REST: Modbus, DLMS, NTP, time zone      ✅
       └─ /*      →  React/Vite SPA (reads /api/regs live)     ✅ Phase 4 (partial)

Register Pool (libmdcu-pool)  ← shared /dev/shm, linked by HMI + firmware + dlms-poller

dlms-poller (own process)     ← polls the meter, writes values + status to the pool  ✅

Touchscreen (LVGL HMI)
  └─ menu.c tabs
       ├─ Overview  (device, CPU/temp/mem gauges, network,
       │             protocol status, Fieldbus RS-232/485/CAN)  ✅
       ├─ PLC       (state, cycle, I/O, program)          ✅
       ├─ Protocols (Modbus TCP — config + live regs)     ✅ Phase 1
       ├─ DLMS      (status, meter id, readings — via dlms_view)  ✅ Phase 2
       ├─ IoT       [stub → flesh out]                    ⚠️
       ├─ Settings  [stub → flesh out]                    ⚠️
       └─ About     [stub → flesh out]                    ⚠️
```

---

## Phase status overview

| # | Phase | Status |
|---|-------|--------|
| 0 | Layer bootstrap + silent boot + HMI source migration into meta-miniplc | ✅ DONE |
| 0.5 | Display fix — switch fbdev → DRM for VC4 KMS 7" DSI panel | ✅ DONE |
| 1 | Modbus TCP backend in LVGL app | ✅ DONE & VERIFIED ON HARDWARE |
| 2 | DLMS/COSEM master (`dlms-poller`) | ✅ DONE & VERIFIED ON HARDWARE against a simulated meter (2026-11-16); not yet tried against a real meter |
| 3 | Protocol config REST in plc-firmware | ⚠️ PARTIAL — register-pool REST, `/api/config/modbus/master*` and `/api/config/dlms/master*` done & verified on hardware; NTP done; no protocol *data* endpoints (values are read via `/api/regs`) |
| 4 | Web frontend wiring | ⚠️ PARTIAL — Modbus and **DLMS / COSEM** config pages live (DLMS: connection, readings editor with OBIS presets, live values decoded from the pool, status); other protocol pages are placeholders |
| 5 | Yocto integration & build cleanup | partial — gurux-dlms + dlms-poller recipes done and in the packagegroup; full image built, flashed and tested 2026-11-29 |

**Also landed (cross-cutting):** `libmdcu-pool` shared register pool
recipe; HMI Overview redesign (device/gauges/network/protocol/Fieldbus
cards); FlexiDon iX branding + logo on HMI header and web sidebar;
**NTP / time sync** (chrony + REST config + web Settings page + HMI epoch
pool mirror) — see the NTP section below.

**Next phase:** tag model (on-device Unified Namespace), see
`Docs/design/01-tag-model.md` (approved 2026-11-29).

**Step 1 done (2026-11-29): pool lock fix**, `libmdcu-pool` r3. The old global
seqlock was unsafe with several writer processes (torn reads; a writer killed
mid-write hung every multi-word reader). Now a robust, priority-inheriting mutex
plus seqlock, with a 100 ms limit if a writer is frozen, and a locked pool
creation. The segment name now carries the layout number. `tests/pool/` passes on the
PC and the Pi; on the Pi with the new library: DLMS 7/7, faults 18/18, DLMS REST
39/39, time zone 24/24. Not yet in a flashed image (library swapped on the Pi).

**Step 2 done (2026-11-29): tag table**, `libmdcu-pool` r4 (`mdcu_tag.h`,
`mdcu_tag.c`, segment `mdcu_pool.v3`). It was not used by anything at that point. `tests/pool/tag_test.c` passes on the PC and the Pi,
and the Pi regression tests above were rerun with the same result.

**Step 3 done (2026-11-29): tag registry and REST**, `plc-firmware` r7. Tags are
built from the DLMS and Modbus settings plus four `sys.*` tags and served at
`/api/tags` and `/api/tags/values`; edits are kept in `/etc/plc/tags.json`. A save
now refuses repeated reading names, multiplier 0, and pool addresses used by the
other protocol. Drivers did not write tags yet at that point. `tests/tags/` passes on the Pi; 100 tags are served in 34-66 ms.

**Step 4 done (2026-11-29): `dlms-poller` (r2) writes tags with quality**, and the
HMI (r18) writes the `sys.*` tags. A value that does not fit its data type is now
bad / out-of-range instead of wrapping. Each tag has an origin (meter + OBIS code), so
a changed reading never shows the old quantity as good. Segment `mdcu_pool.v4`,
`libmdcu-pool` r5, `plc-firmware` r8. On the Pi: `tests/dlms/run_tags_test.py` 28/28,
tags API 81/81, pool tests and all earlier tests pass. Simulated meter only.

**Step 5 done (2026-11-29): `modbus-poller`** (r0), out of the HMI (r19). Values are
low word first like DLMS. One bad reading or silent unit no longer stops the others,
`pollMs` works, saving Modbus settings no longer restarts the HMI, and a device that
never answers no longer holds up the screen. The supervisor is shared with
`dlms-poller` (`driver-common/`), the settings parser with the firmware and HMI
(`modbus-common/`). On the Pi: `tests/modbus/` 42/42 (Modbus TCP; RTU untested) and
all earlier tests pass. 
**Step 6 done (2026-11-29): web and HMI on tags.** New Tags page (search, filter,
edit label / unit / scale / offset / stale limit / description), device name on the
Modbus and DLMS pages, and quality per reading on the Status and DLMS pages. The HMI
(r20) shows tags with one generic tile function: stale or bad values dimmed with
their state. Checked in the browser (light, dark, phone width, firmware stopped,
poller stopped); the HMI tiles still have to be looked at on the touchscreen.
`plc-firmware` r10. All tests pass on the Pi: Modbus 42/42, DLMS tags 28/28, tags API
81/81, pool 164/164, DLMS 7/7, faults 18/18, DLMS REST 39/39, time zone 24/24.
**The tag phase is complete** and in the full image built 2026-11-29 (`d3ccb74`).

---

## Display layout (2026-12-18)

- **Layout**: a 40 px status bar (logo, name, Ethernet, Wi-Fi, PLC state chip, clock) and an
  84 px side menu replace the 60 px header and the top tabs; pages get 716 x 440.
- **Side menu**: Overview, PLC, Screens, Protocols, IoT, Settings, About. Protocols is one
  page with a drop-down (Modbus, DLMS, each with its state); the last choice stays.
- **Pages**: cards with rows of name and value; every tag value has a quality chip (good,
  stale, bad). Settings and About are lists.
- **Overview** stays as it was (device card, three dials, network, protocol status, fieldbus
  below), only fitted to the narrower page.
- **PLC**: Run, Stop and Reset on the page open the same PLC mode dialog as before.
- **Settings**: Network, Time, Theme (tap to switch), Update, Restart device. Restart asks
  Yes or No first, then runs `/sbin/reboot` (the shutdown scripts stop everything in order).
  The Logging row (a fixed "info", never wired to anything) is gone.
- **Network screens**: the Automatic/Fixed, Wi-Fi and security switches showed the choice
  before the tap (LVGL sends a button matrix's VALUE_CHANGED on press, the checked mark moves
  on release); they now report on release (`LV_BUTTONMATRIX_CTRL_CLICK_TRIG`).
- **Screens**: the user's own pages, design `Docs/design/05-screens.md` (approved 2026-12-18),
  all 8 steps done 2026-12-18. Up to 128 pages of 64 objects (Text, Number, Text value, Lamp,
  Bar, Gauge, Trend, Picture, Button, Number input) in `/etc/plc/screens.json`, pictures in
  `/etc/plc/screens/`. Made on the web page under Configuration > Screens (below PLC): drag
  and drop on a 716 x 400 canvas with live values, preview, save to device. Buttons and inputs
  change only `plc.*` variables of the running program, with limits and a Yes/No question,
  through plc-runtime's new `set` command. Results and what turned out differently: design §13.
  plc-runtime r2, plc-firmware r24, miniplc-hmi r36, lvgl r7 (fonts 32 and 48), mini-plc-web r15.
  On the Pi: `tests/screens/run_screens_test.py` 26/26; jitter gate (`--runtime`, 3 min) passed,
  latest start 246 us, no missed cycle.
- `miniplc-hmi` r35. Pictures on the PC: `tests/hmi/hmi_shot DIR 2 0 1 2 3 7 4 5 6 8`.
- On the Pi (2026-12-18): checked by hand on the touchscreen. Jitter test passed: probe all
  loads, worst start 0.16 ms; plc-runtime 2 min, 12,476 cycles, late max 0.26 ms, none missed.

---

## Versions and the About screens (2026-12-13, product version 1.2.0)

- **One product version**, `FLEXIDON_VERSION` in `conf/layer.conf` (now 1.2.0). Raise it for
  every release and say so in the commit. Each part keeps its own build number (its `PR`).
- Each of the eight recipes inherits `classes/flexidon-part.bbclass`: it installs
  `/usr/share/flexidon/parts/<recipe>` (name, version, build, pid files). The image writes
  `/etc/flexidon-release` (version, build time, commit, the parts as built) with
  `scripts/flexidon-release.sh`, and installs `os-release`. Parts copied on by hand later
  show as "changed since"; run the script on the device (ROOT=/) after such a copy if it
  should count as the release.
- `recipes-miniplc/about-common/flexidon_about.c` reads all of it for both screens:
  `GET /api/system/about` (web About page, Overview device card; `/api/system/version` and
  `/api/status` report the same version) and the display's About tab and Settings version
  tile. Same six tiles: version, build, kernel, hardware, license, credits; the web page
  adds the parts (version, build, running) and the open-source list.
- The made-up device data on the web Overview (model, firmware v0.4.1, serial FX24-000137)
  is gone. Serial: the Raspberry Pi's own until there is a product serial.
- **2026-12-13, second step: customer screens without deep technical detail.** About
  (web and display) now shows the product as sold: name, version, release date, serial,
  model, network, support, manufacturer, licenses. It comes from `/etc/flexidon-device`
  (`about-common/flexidon-device`, placeholders: FlexiDon iX-100, FX-100 rev R1, Your
  Company Ltd., example.com addresses; the serial is SERIAL_PREFIX plus the board's last
  8 digits until there is a product serial). The technical part moved to web Status >
  Diagnostics (`GET /api/system/diagnostics`), open to all until there is a login.
  The open-source licenses page (`/about/licenses`, `GET /api/system/licenses`) lists every
  component of the image (125) with its license texts and the GPL/LGPL source-code offer;
  the image copies the texts with `scripts/flexidon-licenses.sh` (one folder per recipe,
  about 3 MB; Yocto's COPY_LIC_DIRS would repeat the kernel's for every module).
  Before selling: real company data in `flexidon-device`, a real source-offer address,
  and a legal check of the GPL/LGPL duties (Gurux, libmodbus relinking).
  On the Pi (copied: firmware r19, HMI r29, web r12, device file, license texts); jitter
  test passed again (probe worst start 0.17 ms, real plc-runtime 0.25 ms, 0 missed).
- Not done: updating the software from the screens (the Settings tile says "no updates yet").
- Tests: `tests/about/run_host_test.sh` (PC) 25 + 16 checks; on the Pi
  `tests/about/run_about_api_test.py` 25/25 (read only). Jitter test: probe all loads,
  worst start 0.16 ms; real plc-runtime 2 minutes, 0.34 ms; 0 missed.
- On the Pi (copied, no image yet): firmware r18, HMI r28, web r11, the eight part files,
  the release file and os-release. The other parts' programs are unchanged code and were
  left running.

---

## DHT11 temperature and humidity sensor (2026-12-13)

- **Wiring:** DATA on GPIO4 (physical pin 7), VCC on **3.3 V** (pin 1, never 5 V: a module's
  pull-up would put 5 V on the GPIO), GND on pin 6. `FLEXIDON_DHT11_GPIO` in `conf/layer.conf`
  (empty: no sensor).
- **Kernel reads it:** overlay `dht11` built with the kernel and named in `config.txt`
  (`rpi-config` bbappend). Two kernel patches were needed on this RT kernel:
  - 0003: the interrupt is requested once (probe), not threaded. The driver requested it
    after every start pulse: on PREEMPT_RT `request_irq()` created a thread in 6.1 ms (ftrace)
    and the sensor's whole answer is ~4 ms, so every read failed ("Only 0 signal edges").
    Not threaded it still took 0.2 to 1.5 ms and lost the first bits ("Only 55 signal edges",
    half the reads). Now counting starts before the line is released.
  - 0004: newer DHT11s send tenths (`60 0 28 1` = 60 %RH, 28.1 °C); the driver refused every
    reading that was not a whole degree ("Don't know how to decode data").
  - 0005: the USB FIQ (Ethernet and Wi-Fi are on USB on the B+) delays the interrupt by 5 to
    15 us thousands of times a second; when it is later than the next edge, two edges merge and
    every later high time is measured between the wrong edges (traced with ftrace: about half
    the reads, while the sensor itself answered 39 start pulses of 40). When the usual decoding
    fails the driver now decodes from the falling edges (76 us for a 0, 120 us for a 1); it
    waits 100 ms for an answer instead of 1 s.
- **`sensor-reader`** (new recipe, own process, normal priority, `driver-common` supervisor):
  reads the IIO files every 2 s into the tags `io.temp1` (i16, 0.1 °C, pool 5100) and `io.rh1`
  (u16, 0.1 %RH, pool 5101), published by `plc-firmware` (stale after 45 s). A failed read is
  tried again a second later; 25 in a row (about 30 s) turn both tags bad (no-connection, or
  out-of-range for an impossible value) with the last value kept. All zeros (DHT11 just after
  power-up) is refused.
- Found on the bench: no answer at all with GND not connected (the module's pull-up still
  held DATA high); and an undervoltage warning while the wiring was wrong.
- Tests: `tests/sensor/run_host_test.sh` (PC, fake IIO directory, 25 checks);
  `tests/sensor/run_sensor_test.py` (Pi) 15/15: 28.6 °C, 56 %RH; good for 30 s, oldest value
  4 s; the reader stopped: stale after 45 s; the driver unbound: bad, and good again after.
- On the bench (Pi B+, image `dff9283` + these parts copied): a single driver read succeeds
  about 2 times in 3 (about 1 in 2 before 0005, never before 0003); with the reader's retry the
  tag stayed good for 3 minutes, value 1.5 s old in the middle, 6.2 s at most.
- Jitter test with the reader running (its interrupt is not threaded, so it comes before the
  PLC): probe all loads, worst start 0.17 ms; real plc-runtime 2 minutes, 12369 cycles, latest
  start 0.25 ms (0.26 ms before); 0 missed.

---

## Network settings (2026-12-13, web and display)

- Web **Settings** has two tabs: **Time & NTP** (as before) and **Network**: Ethernet
  (Automatic (DHCP) or Fixed: address, mask, gateway, two DNS servers; link and speed),
  Wi-Fi (Off, Join a network: search list, hidden networks, WPA2 or open, Automatic or
  Fixed; Hotspot: the device is the access point at 192.168.50.1/24 and hands out
  .10 to .100, channel 1 to 13), the country (channels and power), CAN (shown only:
  "no CAN board found"; bit rate and CAN board later), the device name.
- **Safe apply on the web:** a change is applied at once and undone by the device after
  60 s unless Keep is pressed (banner on every page with the countdown, Keep and Undo; a
  link to the new address when the page loses the device). A restart with a change
  waiting undoes it too. The display applies at once (it cannot lose the device) and can
  keep or undo a change waiting from the web.
- **Display:** the Settings NETWORK tile (Ethernet's address, what Wi-Fi does) opens a list
  (Ethernet, Wi-Fi, CAN, device name) and an editor for each with the on-screen keyboard
  (`miniplc-hmi/files/net_view.c`); searching, applying and the Wi-Fi state run
  `flexidon-net` in a thread of their own.
- **One module for both:** `recipes-miniplc/net-common/`: `flexidon_net.c` (settings
  `/etc/plc/network.json` mode 0600, checks with sentences for the user, the system files:
  `/etc/network/interfaces`, `/etc/resolv.conf` when Ethernet is fixed, `/etc/hostname`,
  `/etc/hosts`, `/etc/flexidon/net/` for Wi-Fi), `flexidon-net` (apply, apply --confirm,
  keep, undo, boot, scan, status; restarts only what changed), `flexidon-net-if` (one
  interface up or down), init script `flexidon-network` (S05, replaces `mdcu-network`).
  REST: `GET/POST /api/config/network`, `POST .../keep`, `.../undo`, `GET .../scan`,
  `.../status` (`plc-firmware` `api/rest_netcfg.c`). Passwords never come back.
  Hotspot with what is in the image: wpa_supplicant in AP mode and BusyBox udhcpd.
  The display's old `/etc/mdcu/network.conf` is read once if there is no network.json.
- Found on the Pi: `ifdown` reads the new interfaces file, so it does not stop Ethernet's
  DHCP client; dhcpcd also ignores a stop with the link down. `flexidon-net-if` stops it
  first; it also puts the fixed DNS servers back after a DHCP client rewrote resolv.conf.
- Tests: `tests/net/run_host_test.sh` (PC) 52 + 21 + 16 checks; on the Pi
  `tests/net/run_net_api_test.py` 35/35 (device name kept, undone, undone by itself after
  59 s; Ethernet fixed at the same address and automatic again by itself; hotspot on and
  off; a real Wi-Fi search, 10 networks). Joining a WPA2 network: done by hand on the Pi
  (connected, address from DHCP; Wi-Fi off not kept was undone and it reconnected). With
  both up, Ethernet is the default route (metric 1002 against 3003). Display pictures:
  `tests/hmi/hmi_shot` 10 to 15. Jitter test passed: probe all loads, worst start 0.17 ms;
  real plc-runtime 2 minutes with 12 Wi-Fi searches meanwhile, 0.26 ms; 0 missed.
- DNS order (done the same day): every interface has a dhcpcd of its own, so the one of
  Wi-Fi put Wi-Fi's DNS server first. `/etc/dhcpcd.enter-hook` (net-common, installed by
  plc-firmware r21) puts Ethernet first; checked on the PC with dhcpcd's own ordering code
  and on the Pi with both connected.
- Default device name `flexidon` (`FXN_HOSTNAME`), also the image's (base-files bbappend,
  `hostname = "flexidon"`), not the board's `raspberrypi`. HMI r31.
- Open: settings for CAN.
- On the Pi (copied): firmware r20, HMI r30, web r13, `flexidon-net`, `flexidon-net-if`,
  `flexidon-network` (rc links), `mdcu-network` removed. init-ifupdown r7.fx1 (the default
  interfaces: Ethernet automatic) comes with the next image.


## MQTT phase (Docs/design/03-mqtt.md) ✅ DONE & VERIFIED ON THE PI (2026-12-11)

Steps 0-9 built and tested; details per step in the design, §13.

- **`mqtt-publisher`** (r6, own process under the shared supervisor): JSON over MQTT 3.1.1
  to any standard broker, QoS 1 (or 0), status message with last will, meta message.
  Four publish methods: periodic, on a trigger bit, leaving a range, entering a range
  (hysteresis, once at start, at most once a second per rule). Tags with quality, raw
  register ranges. 1024 messages buffered in memory while the broker is away, oldest
  first afterwards, oldest dropped and counted when full. TLS: own CA or the system
  store, server check, client certificate; every failure in words.
- **Status** in the pool (`MDCU_SYS_MQT_*`) and as tags (`mqtt.connected`, `mqtt.sent`,
  `mqtt.buffered`, `mqtt.dropped`), and as `/run/mqtt-publisher.json`.
- **REST** (`plc-firmware` r15): `GET|POST /api/config/mqtt` (password and TLS key never
  sent back), `GET /api/config/mqtt/status`. Settings `/etc/plc/mqtt.json` (0600), TLS files
  `/etc/plc/mqtt/`.
- **Web** (`mini-plc-web` r8): IoT > MQTT page (broker, TLS, rules editor, live status);
  Overview tile. **Touchscreen** (HMI r24): IoT tab and the Overview row, read only.
- **Tests:** PC 349 checks (`tests/mqtt/run_host_test.sh`, includes outages and TLS); on the
  Pi `run_mqtt_api_test.py` 53/53 and `run_mqtt_test.py` 34/34 (all four methods driven by
  a PLC program and the Modbus simulator; broker, device and publisher faults; no message
  lost or sent twice). Jitter test with the publisher at 6 messages a second: probe 0.17 ms,
  plc-runtime 0.28 ms worst start, 0 missed.

**Open:** a real cloud broker (only Mosquitto on the PC so far);
24-hour run; not yet in a flashed image (binaries copied to the Pi).

### Sparkplug B (Docs/design/04-sparkplug.md), on the Pi since 2026-12-12

- **Two services of one program**, each with its own broker, login, certificates, settings
  and status: `mqtt-publisher` (JSON) and `sparkplug-publisher` (`mqtt-publisher
  --sparkplug`). Saving one never disturbs the other. Settings `/etc/plc/sparkplug.json`
  (0600), TLS files `/etc/plc/sparkplug/`, status `MDCU_SYS_SPB_*` and `mqtt.spb_*`.
- **Edge node:** births with type, unit and quality, will, rebirth command, primary host,
  backlog marked historical. No writes from the host.
- **Publish rules (2026-12-17, user's change of decision 4):** up to 16 rules with exactly
  the four JSON methods (periodic, trigger bit, value leaves / enters a range), the same
  parser and editor as JSON, tags only (`"*"`, `group.*`, ids); when a rule fires its tags
  go out as they are now, changed or not. No deadband and no minimum interval any more.
  Settings without rules get rule `changes`, periodic 1 s on the clock, every tag.
  Births carry only the tags of the enabled rules; any tag of the pool can be chosen (the
  Tag groups setting is gone). DATA metrics carry their datatype: Ignition's MQTT Engine
  dropped DATA without it, so its tags only changed on a rebirth.
  Per-rule counts in the status.
  Versions: mqtt-publisher r11, plc-firmware r23, miniplc-hmi r32, mini-plc-web r14.
- **REST** `/api/config/sparkplug`; **web** IoT Protocols > MQTT > JSON / Sparkplug B;
  **HMI** IoT tab, top row JSON, bottom row Sparkplug B.
- **Versions:** mqtt-publisher r9 (0.11.0), plc-firmware r17, miniplc-hmi r27, mini-plc-web r10.
- **Tests:** PC 580 checks; on the Pi `run_mqtt_api_test.py` 66/66, `run_mqtt_test.py`
  34/34, `run_both_test.py --timing` 40/40 and `--gate` 44/44 (TLS, rebirths, both brokers
  dropped every 10 s): worst scan start 0.17 ms probe, 0.25 ms plc-runtime, 0 missed.

**Open:** check with Ignition; the HMI IoT tab looked at on the panel.

---

## PLC phase (Docs/design/02-plc.md)

Built and tested on the Pi B+ on 2026-11-29:

- **Real-time kernel** (5.15.92-rt57 plus two patches): scan start at most 0.17 ms late in
  60,000 cycles under full load; the stock kernel was up to 14.5 ms late and missed cycles.
- **`plc-runtime`** (r0) replaces the ladder engine, GPIO and plugin code that was in
  `plc-firmware` (r11): own process, constant cycle, safe outputs, faults, versions, roll back,
  retained values. `plc-compiler`: LD and ST, checks, test cases, simulator.
- **Web page** Configuration > PLC: ladder and text editors, variables, tests, trend, runtime,
  simulation, online view, examples, import / export.
- Tests: host 270 + 49 (and 200,000 damaged images), PLC API 63/63, jitter all pass; earlier tests
  all pass on the new kernel.

- **Touchscreen** (HMI r21): PLC tab and Overview show the PLC's real state, I/O, program and
  timing from the tags (`plc_view.c`; they were fixed texts). CPU LOAD is now CPU
  use, not the load average. 3 min full load with the tab open: 0.26 ms late, 0 missed.

- **PLC mode on the touchscreen** (HMI r22): a tap on PLC STATE opens RUN / STOP (idle), and
  RESET FAULT after a fault. `plc_ctl.c` talks to plc-runtime's socket from a thread of its own.

**Open:** 24-hour run; touch by hand: drag and drop; no login on the web interface and no PIN
for the PLC mode on the touchscreen.

---

## Phase 0 — Layer bootstrap ✅ DONE

Done in commits `87d686b`, `01b3dd3`, `7b69844`.

- meta-miniplc layer registered (priority 20)
- `rpi-test-image.bbappend` pulls in `packagegroup-miniplc`
- All three product packages (`miniplc-hmi`, `plc-firmware`, `mini-plc-web`) build
- HMI source migrated from `~/Projects/LVGL/Yocto_LVGL_Experiments/` →
  `recipes-miniplc/miniplc-hmi/files/`.  Yocto_LVGL_Experiments is now
  considered abandoned; all application-level changes live in this layer.
- Silent boot restored after the meta-raspberrypi cutover:
    - `rpi-config_git.bbappend` — `disable_splash=1 avoid_warnings=1`,
      `dtoverlay=vc4-kms-dsi-7inch` when VC4
    - `rpi-cmdline.bbappend` — `DISABLE_RPI_BOOT_LOGO=1`,
      `CMDLINE_DEBUG="quiet loglevel=3 vt.global_cursor_default=0 consoleblank=0"`

---

## Phase 0.5 — Display fix ✅ DONE

**Symptom:** 7" DSI panel rendered mostly black; touch worked.

**Root cause:** LVGL fbdev driver on VC4 KMS (`/dev/fb0` provided by
`vc4drmfb`) leaves the panel mostly black even with
`LV_LINUX_FBDEV_RENDER_MODE_DIRECT`.  Our own `lv_conf.h` already flagged
this with a comment recommending the DRM driver.

**Fix:**
- `main.c` — `disp_init()` now tries `lv_linux_drm_create()` on
  `/dev/dri/card0` first; falls back to fbdev only if KMS is missing
- `miniplc-hmi_1.0.bb` — `RDEPENDS:${PN} += "libdrm"`,
  `OECMAKE_C_FLAGS:append = " -I${STAGING_INCDIR}/libdrm"`
- `CMakeLists.txt` — `pkg_check_modules(DRM REQUIRED libdrm)` + link
- `miniplc-hmi.init` — don't bail when only `/dev/dri/card0` is present;
  redirect stdout+stderr to `/var/log/miniplc-hmi.log` via a `sh -c`
  wrapper (busybox `start-stop-daemon` has no `--stdout/--stderr`)

**Verified on hardware** with the 7" panel — clean render at 800×480.

---

## Phase 1 — Modbus TCP backend ✅ DONE & VERIFIED

**Goal:** Make the Protocols-tab Modbus client actually talk to field devices.

**What landed:**
- `files/modbus.c` — all libmodbus calls via `lmb_*` bridge:
  `new_tcp` → `set_slave` → `set_response_timeout(2s)` → `connect` →
  `read_registers` (FC 0x03).  Auto-disconnect on read failure so UI
  retries cleanly.
- `files/libmodbus_bridge.c` — thin shim isolating libmodbus's
  `modbus_*` symbols from our `mb_*` API.  Avoids the name clash that
  would otherwise force us to rename our public functions.
- `files/modbus.h` — public API (`mb_init/connect/read/get_data/...`).
- Config persistence to `/tmp/modbus_config.txt` (6 lines: ip, port,
  slave, start, nregs, enabled).  Load on `mb_init`, save on modal apply.
- `files/menu.c`:
    - `protocols_update()` polls registers on the Protocols tab,
      auto-reconnects when `enabled && !connected`
    - Settings modal save callback writes config + reconnects
    - `menu_loop()` dispatches `protocols_update()` when that tab is active

**End-to-end test** lives in `tests/modbus/`:
- `modbus_sim.py` — pymodbus 3.13 SimData/SimDevice TCP slave, seeds
  R0..R9 with `[1111, 2222, ..., 10000]`
- `run_phase1_test.py` — starts sim on host, writes config on Pi over
  SSH, restarts HMI, scrapes `/var/log/miniplc-hmi.log` for connect +
  matching register values, asserts PASS

```bash
python3 meta-miniplc/tests/modbus/run_phase1_test.py
```

### Phase 1 — known follow-ups (not blockers)

- Resolved since: config moved to `/etc/plc/modbus_master.json`, and polling
  runs on every tab (`menu_loop()` calls `mb_poll_all()` unconditionally).
- `run_phase1_test.py` was replaced by `run_modbus_test.py` on 2026-11-29, when the
  master moved into its own process (`modbus-poller`).
- Modbus polling still runs on the HMI's UI thread, so an unreachable slave can
  stall the screen.

---

## NTP / time sync ✅ DONE & VERIFIED ON HARDWARE

**Goal:** The Pi B+ has no RTC battery (boots to 2018), so give it a
configurable NTP client plus a UI to manage servers and sync cadence.
chrony owns the time; the firmware owns its config; the web Settings page
drives it.

**What landed:**

- **Yocto** — `packagegroup-miniplc.bb` pulls `chrony` + `chronyc`. chrony
  ships a sysvinit script (`/etc/init.d/chronyd`) that auto-starts via
  `update-rc.d` defaults. Now baked into `rpi-test-image`.
- **Firmware REST** (`plc-firmware-src/api/rest_api.c`) — owns
  `/etc/plc/ntp.json` and regenerates `/etc/chrony.conf` from it:
  - `GET  /api/config/ntp` — current config (or built-in default:
    disabled, `pool.ntp.org`, 1024 s)
  - `POST /api/config/ntp` — validate `{enabled, servers[], syncIntervalSec}`,
    persist JSON, rewrite `chrony.conf` (`server <h> iburst minpoll/maxpoll`,
    `makestep 1 -1` so a battery-less boot always steps), restart/stop chronyd
  - `GET  /api/config/ntp/status` — parses `chronyc -n tracking`
    (reference server, stratum, last offset, last sync epoch, synchronized)
  - `POST /api/config/ntp/sync` — `chronyc makestep` to force an immediate step
  - Host-name allow-list on servers rejects shell/config-injection chars.
    Path defines added to `plc-firmware-src/core/paths.h`
    (`MINIPLC_NTP_CFG`, `MINIPLC_CHRONY_CONF`).
- **Web** (`recipes-miniplc/web/src/`) — `pages/Settings.jsx` NTP card +
  `api/ntp.js` (live endpoint with graceful demo fallback; reports
  `source: "live" | "demo"`).
- **HMI epoch mirror fix** (`miniplc-hmi/files/menu.c`) — the SYS-slot pool
  writes (epoch, uptime, CPU temp, heartbeat) were trapped in
  `overview_update()` and froze on other tabs, so the web "Device Clock"
  stalled after a step. Moved into a screen-independent `sys_pool_update()`
  called every `menu_loop()` pass, so `MDCU_SYS_EPOCH` now tracks wall clock
  on any tab.

**Verified on hardware:** chrony stepped the clock 2018 → 2026-08-05
17:07 UTC; all four REST endpoints work through nginx; status reports real
server/stratum/offset with `synchronized: true`; web Device Clock tracks
wall time on every tab.

---

## Phase 2 — DLMS/COSEM ✅ DONE & VERIFIED ON HARDWARE (simulated meter)

**Goal:** Add DLMS client tab so the HMI can read IEC 62056 smart meters.

### Update 2026-11-16 — DLMS poller moved into its own process

To keep the GPL contained, all Gurux-linked code now lives in a **standalone
`dlms-poller` process** (`recipes-miniplc/dlms-poller/`, LICENSE
`GPL-2.0-only & MIT`). It is the only binary that links `libgurux_dlms`;
`miniplc-hmi` no longer does (checked with `objdump -p`).
- `dlms-poller` — `dlms_poller_main.c` (opens the pool, loads the config,
  ticks `dlc_poll_all()` every 250 ms), `dlms_master.{c,h}`,
  `dlms_gurux_bridge.{c,h}`, sysvinit script `/etc/init.d/dlms-poller`
  (log: `/var/log/dlms-poller.log`), in `packagegroup-miniplc`.
- `recipes-miniplc/dlms-common/dlms_config.{c,h}` — the Gurux-free JSON config
  types + parser, shared by the poller and the HMI (kept in its own dir so the
  poller's `CMakeLists.txt` can't shadow the HMI's via FILESEXTRAPATHS).
- HMI: `dlms_view.{c,h}` — read-only view (config file + pool). The DLMS tab
  and Overview tile use it; the HMI no longer polls DLMS.
- Pool: new `MDCU_SYS_DLM_METERID` (SYS+22..37, 32 ASCII bytes) so the HMI can
  show the meter id without linking the poller.
- Firmware: saving the DLMS config now restarts `dlms-poller`, not the HMI.
- **Deployed & verified on the Pi (2026-11-16, at 192.168.137.183):** at
  runtime the HMI maps no Gurux library and the poller does; Phase 2 test 7/7,
  Phase 3 REST test ALL PASS, meter id read back from SYS 22..37, web DLMS /
  Status / Overview pages live. Saving DLMS config restarts the poller, which
  reloads (checked).
- Found on that Pi: chronyd had **no boot link**; registered `S20chronyd` on the
  device (a flashed image gets it from the chrony package).

### Update 2026-11-29 — fault handling (verified on the Pi)

- **Dead poller is no longer shown as connected.** A crashed poller can't clear
  its own flags, so it now refreshes `MDCU_SYS_DLM_ALIVE_SEC` (SYS+38..39,
  CLOCK_MONOTONIC, so clock steps don't matter); firmware, HMI and web treat the
  link as down when that is 0 or > 10 s old. Status gained `pollerRunning`, and
  `enabled` comes from the config file when the poller isn't running. Web shows
  readings only while connected (the pool keeps the last values).
- **Supervisor**: `dlms-poller` forks the worker and restarts it if it dies
  (2 s, doubling to 30 s). A *hung* worker is reported but not restarted.
  `init.d/dlms-poller stop` waits until it is really gone.
- **Clock after an outage**: chrony's DNS retry delay doubles up to 3584 s, so
  the (RTC-less) clock could stay wrong for an hour. `core/ntp_watch.c` checks
  every 30 s for unresolved servers and runs `chronyc refresh`. Measured: synced
  12 s after DNS returned, from 2018, with the poller unaffected by the jump.
- Verified: `run_fault_test.py` 18/18 (hang, crash, meter loss, stop, orphan; HMI
  and firmware keep running), Phase 2 7/7, REST 39/39, time zone 24/24, host
  test, and a reboot (all services start, clock synced, meter read).

The bullets below describe the behaviour; file locations are as above (the
master originally lived inside the HMI and was polled from `menu_loop()`).

### What landed

- `dlms-poller/files/dlms_master.{c,h}` — the poller. Public API is `dlc_*`
  (Gurux owns `dlms_*`, so files are `dlms_master.*`, not `dlms.*`). Owns one
  meter association + up to 32 read entries (Data/Register attribute by OBIS),
  mirrors raw values into the pool with the pool's typed setters (**low word
  first** — differs from the Modbus master's hi-word-first ABCD mirror),
  publishes status into new `MDCU_SYS_DLM_*` SYS slots, rate-limits itself via
  `pollMs`, backs off 10 s after a failed connect.
- `dlms_gurux_bridge.{c,h}` — the only file that includes Gurux headers; owns
  the socket and DLMS/TCP WRAPPER exchange. NONE and LOW authentication.
  No ciphering / HLS, no HDLC/serial.
- `dlms-common/dlms_config.c` — parses `/etc/plc/dlms_master.json`.
- `menu.c` — DLMS tab shows live data through `dlms_view`.
- Build: `gurux-dlms` recipe (built with `-DDLMS_IGNORE_SERVER`, headers
  installed under `gurux-dlms/include/` because some include `../include/`),
  linked only by `dlms-poller`.

### Phase 3/4 for DLMS (done 2026-11-15, verified on the Pi)

- **REST** (`plc-firmware-src/api/rest_api.c`): `GET|POST /api/config/dlms/master`
  and `GET /api/config/dlms/master/status`, modelled on the Modbus master
  endpoints. POST validates everything (ip, port, addresses, pollMs, auth,
  per-read OBIS / dataType / objectType / attribute / unit / name / pool
  footprint inside the R range, max 32 reads), writes
  `/etc/plc/dlms_master.json` (**mode 0600**) and restarts `dlms-poller`. The LOW-auth
  password is **write-only**: GET returns only `passwordSet`, and an empty
  password on POST keeps the stored one. Status comes from the `MDCU_SYS_DLM_*`
  pool slots the poller publishes.
- **Web** (`web/src/pages/Dlms.jsx`, `api/dlms.js`): Configuration > Industrial
  Protocols > DLMS / COSEM (second entry, after Modbus). New readings default
  to the next free pool address. Live values are the pool words behind the
  *saved* config, decoded low-word-first.
- **Status page** (`web/src/pages/Status.jsx`): lists only *configured*
  protocols — a protocol's tab, polling and pool-usage rows appear once it has
  a host/reads (so with Modbus unconfigured there is no Modbus tab). DLMS tab:
  health strip + live values decoded from the pool.
- **Overview > Protocol Status** (web + touchscreen): Modbus and DLMS tiles are
  now live (connected / connecting / disconnected / disabled) and appear only
  once configured. The other tiles (MQTT, OPC UA, PLC Runtime) are still
  placeholders with made-up status. Shared "configured" logic:
  `web/src/domain/protocols.js`.
- **HMI**: optional per-read `unit`; the DLMS tab shows status, meter id, last
  read (+ error count) and the first three readings with value and unit.
- **Tests**: `tests/dlms/run_phase3_api_test.py` (39 checks against the Pi's
  REST API); `dlms_sim.py --live` makes the simulated meter's values move for
  demos.

### Time zone selection (done 2026-11-15, verified on the Pi)

Settings > **Time Zone** card: searchable list of the IANA zones installed on the
device (525), grouped by region, with each zone's UTC offset; the Device Clock
card shows local time in the chosen zone with UTC underneath.
- **Firmware** (`rest_api.c`): `GET|POST /api/config/timezone`,
  `GET /api/config/timezone/zones`. POST validates the name against the real
  zoneinfo files (rejects traversal, `posix/`/`right/`, directories, unknown
  names), then atomically repoints `/etc/localtime` and writes `/etc/timezone`.
- **Device clock stays UTC** (kernel, pool epoch, NTP); only local time changes.
  The HMI clock follows with **no restart** (checked with a long-running
  `localtime()` process on the Pi; the HMI has no `TZ` set).
- **Image**: `packagegroup-miniplc` now pulls every `tzdata-*` region package
  (not `posix`/`right`, ~2.4 MB) and `recipes-extended/tzdata/tzdata.bbappend`
  defaults the zone to UTC. Before this the image had no zoneinfo at all.
  The Pi in use got the files copied in by hand (no image rebuild yet).
- **Tests**: `tests/settings/run_timezone_test.py` (24 checks on the Pi).
- **Overview**: the page header (top right) shows the device's current date and
  time in the chosen zone, with its UTC offset, ticking every second.

### Still open

- Try a real meter (the simulator only proves protocol conformance for the
  happy path; vendor quirks, ciphering and big object lists are untested).
- Not checked: the touchscreen itself (DLMS tab, Overview tiles, clock,
  "Poller stopped").
- Overview: OPC UA is still a placeholder (CPU load, memory, network, MQTT and the
  PLC are real now).
- DLMS not supported: ciphering, HLS authentication, HDLC over serial/optical,
  profile generic / block-heavy objects, push/notifications.

### Original plan (kept for reference)

### New files

| Path | Purpose |
|------|---------|
| `recipes-miniplc/miniplc-hmi/files/dlms.h` | Config struct, data struct, prototypes |
| `recipes-miniplc/miniplc-hmi/files/dlms.c` | Implementation using gurux.dlms.c |
| `recipes-miniplc/miniplc-hmi/files/dlms_gurux_bridge.c/h` | Shim around gurux's C API (same pattern as `libmodbus_bridge.c`) |
| `recipes-protocols/gurux-dlms/gurux-dlms_git.bb` | ✅ Yocto recipe for gurux.dlms.c — **GPL-2.0-only, dual-licensed (see licensing note below)** |

### DLMS config struct (mirror modbus.h)

```c
typedef struct {
    char ip_address[16];
    uint16_t port;           // default 4059 (DLMS/TCP)
    uint8_t  client_id;      // DLMS client address
    uint8_t  logical_device; // server logical device
    bool     enabled;
    bool     connected;
} dlms_config_t;
```

### LVGL tab work

- Add `mm_dlms_id` to `MAIN_MENU_ID` enum in `menu.h`
- Add `dlms_create()` in `menu.c` (mirrors `protocols_create()`)
- Tiles: connection status, meter address, last read timestamp, OBIS values
- `dlms_update()` polled from `menu_loop()` the same way as Modbus

### ⚠️ Licensing — decide before shipping

gurux.dlms.c is **GPL-2.0-only** (no "or later"), not MIT; Gurux sells a
commercial license as the alternative (https://gurux.fi/OpenSource).
**Decision (2026-11-16):** the product is a POC, not commercial yet, so we use
the GPL version but keep it contained: only the standalone `dlms-poller`
process links Gurux (that binary is GPLv2); `miniplc-hmi`, `plc-firmware` and
the web UI talk to it only through the register pool / config file, which is
intended to keep them separate works. Shared memory is a grey area, so get
legal advice before distributing commercially. Shipping devices still means
providing the `dlms-poller` (and Gurux) source.
The user has their own DLMS client/server source; the plan is to replace
Gurux with an in-house implementation later and drop the GPL dependency.

### Layer wiring

- `miniplc-hmi_1.0.bb` — add `dlms.c/h` + bridge to `SRC_URI`,
  `DEPENDS += gurux-dlms`, `RDEPENDS:${PN} += gurux-dlms`
- `CMakeLists.txt` — `pkg_check_modules(GURUX REQUIRED gurux-dlms)` +
  link `${GURUX_LIBRARIES}`
- `packagegroup-miniplc.bb` — `RDEPENDS` `gurux-dlms`

### Verification

- New `tests/dlms/` folder with a Gurux Director-compatible server stub
  (or a recorded HDLC trace replay), `run_phase2_test.py` mirroring the
  Modbus test orchestration.

---

## Phase 3 — Protocol plugins in plc-firmware (REST API) ⚠️ PARTIAL

> Partly superseded: Modbus and DLMS config/status REST exist under
> `/api/config/{modbus,dlms}/master`; the clients run in the HMI and
> `dlms-poller`, not in plc-firmware. The plan below was not followed as written.

**Goal:** Wire Modbus TCP and DLMS into `plc-firmware` so the web UI can
configure and monitor them via REST.

**Done so far:** The shared register pool (`libmdcu-pool`) is exposed over
REST — `GET /api/regs?start=&count=` (bulk read) and `GET /api/regmap`
(pool metadata), implemented in `plc-firmware-src/api/rest_api.c`
(commit `540fe40`). `plc-firmware` links `libmdcu_pool.so`. The protocol
polling clients below are still not started.

### Files to change / add

| Path | Change |
|------|--------|
| `plc-firmware-src/api/rest_api.c` | Add routes (see below) |
| `plc-firmware-src/plugin/plugin_api.c` | Implement `GET /api/plugins` to list registered protocols |
| `plc-firmware-src/protocols/modbus_client.c` (new) | libmodbus polling loop, reuses Phase 1 patterns |
| `plc-firmware-src/protocols/dlms_client.c` (new) | gurux.dlms polling loop |

### REST routes

| Method | Path | Body / Action |
|--------|------|---------------|
| `GET`  | `/api/protocols` | List instances + status |
| `POST` | `/api/protocols/modbus` | Save config → `/etc/mdcu/modbus.json` |
| `GET`  | `/api/protocols/modbus/data` | Latest register values |
| `POST` | `/api/protocols/dlms` | Save DLMS config |
| `GET`  | `/api/protocols/dlms/data` | Latest OBIS values |

### Recipe

- `plc-firmware_0.1.bb` — add `protocols/modbus_client.c` and
  `protocols/dlms_client.c` to `SRC_URI` / CMake `add_executable()`

### Verification

- Extend `tests/modbus/` with a `run_phase3_test.py` that POSTs config
  and GETs `/api/protocols/modbus/data`, verifying the same SEED values.

---

## Phase 4 — Web frontend wiring ⚠️ PARTIAL

**Goal:** Connect existing React protocol-config pages to the new REST endpoints.

**Done so far:** The React/Vite source is now migrated in-layer at
`recipes-miniplc/web/` (no longer an opaque tarball only — the recipe
`mini-plc-web` still packages a pre-built `web-dist.tar.gz` regenerated
from it). The dashboard reads the register pool live via `/api/regs`
(`src/api/regs.js`, `src/hooks/useSystemStatus.js`, `src/domain/sysmap.js`).
FlexiDon iX branding + logo added to the sidebar. The Modbus and DLMS config
pages are wired (`pages/Modbus.jsx`, `pages/Dlms.jsx`); the file list below is
the original plan. Still to do: the other protocol pages.

### Files to change (under `recipes-miniplc/web/src/`)

| File | Change |
|------|--------|
| `api/plc_api.js` | Add `getProtocols`, `setModbusConfig`, `getModbusData`, `setDlmsConfig`, `getDlmsData` |
| `pages/ProtocolPage.jsx` | Load live data from `/api/protocols` |
| `protocol/ModbusTCPConfig.jsx` | Wire Save button → `setModbusConfig` |
| `protocol/DLMSConfig.jsx` | Wire Save button → `setDlmsConfig` |
| `monitor/RegisterTable.jsx` | Poll `/api/protocols/modbus/data` |

### Build

```bash
cd recipes-miniplc/web
npm ci && npm run build
tar -czf web-dist.tar.gz -C dist .
# replaces recipes-miniplc/mini-plc-web/files/web-dist.tar.gz
```

---

## Phase 5 — Yocto integration & build cleanup

| File | Change | Status |
|------|--------|--------|
| `recipes-protocols/gurux-dlms/gurux-dlms_git.bb` | Builds `libgurux_dlms.so.0` + headers + `gurux-dlms.pc`; pinned to upstream commit `11a4fefe69` (no release tags) | ✅ builds, QA clean |
| `recipes-miniplc/packagegroups/packagegroup-miniplc.bb` | `dlms-poller` (pulls `gurux-dlms`) + tzdata | ✅ builds |
| `recipes-graphics/lvgl/lvgl_9.4.0.bb` | Verify `lv_conf.h` for both 5" and 7" panels | ⚠️ partial |
| `recipes-miniplc/dlms-poller/dlms-poller_0.1.bb` | Standalone poller | ✅ |
| `rpi-test-image` | Full image with DLMS + time zone | ✅ built and flashed 2026-11-29; on the fresh card: DLMS 7/7, faults 18/18, DLMS REST 39/39, time zone 24/24 |

**Build-host note (tar 1.35 vs pseudo):** on this host (Ubuntu 26.04 /
glibc 2.43) the system GNU tar 1.35 uses `O_PATH` dir fds that pseudo 1.9.0
(kirkstone) can't map, so **every** `do_package` aborts. Fixed by pinning a
locally built GNU **tar 1.34** via `tools/env-fix.sh` (prepended to `PATH`
before `oe-init-build-env`). Full `rpi-test-image` builds cleanly with it.
See `BUILD.md` §4 and `tools/README.md`.

---

## Hardware test harness

Lives in `tests/` at the layer root.  Assumes:

- Pi reachable at `10.42.0.252` (NetworkManager shared link, host = `10.42.0.1`)
- Passwordless SSH to `root@<pi>` (default for `rpi-test-image`)
- Serial console at `/dev/ttyUSB0` @ 115200

Overridable per-script via `PI_IP`, `HOST_IP`, `SIM_PORT`, `PI_SERIAL`
environment variables.

| Folder | Tests | Status |
|--------|-------|--------|
| `tests/modbus/` | Modbus TCP end to end on the Pi | ✅ 2026-11-29 |
| `tests/dlms/` | Simulator, self-check, host poller test, Pi end-to-end, Pi REST, Pi faults | ✅ 2026-11-29 |
| `tests/settings/` | Time zone REST on the Pi | ✅ 2026-11-29 |

---

## Critical-files index (post-Phase-1)

### Register pool — `recipes-miniplc/libmdcu-pool/files/`
- `mdcu_pool.c/h` — 50k×16-bit shared-memory pool + typed accessors
- `mdcu_regmap.h` — register-map layout (shared with firmware + HMI)
- `libmdcu-pool_0.1.bb` — Makefile build → `libmdcu_pool.so` + pkg-config

### Application — `recipes-miniplc/miniplc-hmi/files/`
- `main.c` — DRM-first display init, evdev touch attach
- `menu.c/h` — status bar, side menu and every page (cards of rows, quality chips)
- `net_view.c/h` — the network screens, and `nv_status()` for the status bar and Overview
- `flexidon_logo.c` — compiled-in ARGB8888 brand logo (LVGL has no PNG decoder)
- `modbus_view.c/h` — read-only view of the Modbus master (polling: `recipes-miniplc/modbus-poller/`)
- `dlms_view.c/h` — read-only DLMS view (config file + pool)
- `CMakeLists.txt` — wires lvgl + libmodbus + libdrm + libmdcu-pool + json-c (never gurux)

### PLC firmware — `recipes-miniplc/plc-firmware-src/`
- `api/rest_api.c` — `/api/regs`, `/api/regmap`, Modbus/DLMS/NTP/time zone config
- `api/rest_plc.c` — PLC projects

### Web — `recipes-miniplc/web/` (source) + `mini-plc-web/` (recipe)
- React/Vite source now lives in-layer at `recipes-miniplc/web/src/`.
- `src/api/regs.js` / `src/hooks/useSystemStatus.js` — live `/api/regs` polling.
- `mini-plc-web` recipe packages a pre-built `web-dist.tar.gz` built from
  that source.  See **Phase 4**.

### Yocto
- `recipes-protocols/gurux-dlms/gurux-dlms_git.bb` — ✅ done (Phase 5)
- `recipes-core/packagegroups/packagegroup-miniplc.bb` — add gurux-dlms
