# Design 03: MQTT publisher (north-bound, JSON first)

| | |
|---|---|
| Status | **APPROVED 2026-12-11**, all twelve recommendations in §12 accepted. Screens (web and HMI) are part of the delivery, steps 6 and 7 |
| Builds on | Design 01 (tags) and 02 (PLC, timing gate), `feature/plc` at `dd3a014` |
| Agreed 2026-12-11 | JSON first, Sparkplug B next; any standard broker; publish only; 1024 entries kept in a ring buffer while the broker is unreachable; four publish methods: periodic, bit trigger, value leaves a range, value enters a range (§6) |
| Not in scope | Sparkplug B (next design), writes from MQTT, a broker on the device, cloud-specific setups (AWS IoT Core, Azure IoT Hub), history on the SD card |

## 1. Goal

Publish the device's tags and registers to a customer's MQTT broker, so a SCADA,
Node-RED, Grafana or Unified Namespace sees DLMS, Modbus, PLC, I/O and system
values with unit, quality and time, either on a fixed period or when something
happens.

Done means:

1. The user enters broker, port, login and (optionally) TLS on a web page, defines
   what to publish and when, saves, and messages appear on the broker.
2. Each publish rule has one of four methods: **periodic**, **bit trigger**,
   **value leaves a range**, **value enters a range** (§6).
3. Every value is published with its quality. A bad or stale tag is never sent as good.
4. A broker outage of up to 1024 messages loses nothing: after reconnecting, the backlog
   is sent oldest first with its original timestamps. Beyond that the oldest are dropped
   and counted.
5. When the device or the publisher dies, the broker tells subscribers (retained
   `offline` status, last will).
6. The web page, the web Overview and the touchscreen show the real MQTT state.
7. The PLC timing gate still passes (§8).

## 2. Requirements

| # | Requirement | Source |
|---|---|---|
| R1 | Publish to a standard MQTT 3.1.1 broker | user 2026-12-11 |
| R2 | JSON payload now; Sparkplug B next without redoing the publisher | user, `requirement.docx` §5.2 and §6.2 |
| R3 | Publish only; nothing on MQTT can change the device | user |
| R4 | Keep 1024 entries in a ring buffer while the broker is unreachable | user |
| R5 | Periodic publish, 1 s to 3600 s | user |
| R6 | Publish once on a trigger bit: 0 to 1, 1 to 0, or both, configurable | user |
| R7 | Publish once when a control value goes below a low limit or above a high limit | user |
| R8 | Publish once when a control value comes back between the low and high limit | user |
| R9 | What is published: a tag, a set of tags, a register or a range of registers | user |
| R10 | Login with user and password; TLS with server check and optional client certificate | broker practice |
| R11 | Value + quality + time, never a value without its quality | design 01 |
| R12 | One process per connector; a crash does not touch other processes | design 01 (decision D) |
| R13 | Does not delay the PLC scan | design 02 §4.4 |

## 3. What exists today

| Finding | Where | Effect |
|---|---|---|
| MQTT tiles are fixed text ("Connected") | web `Overview.jsx` `PLACEHOLDER_PROTOCOLS`, HMI `menu.c` protocol row and IoT tab | Shows a connection that does not exist; replace |
| Web menu entry `IoT > MQTT` exists, page is a placeholder | `web/src/layout/navModel.js` | The page goes there |
| `libmosquitto` 2.0.20, `mosquitto_pub/sub` and OpenSSL 3 are **already on the Pi** | `packagegroup-rpi-test.bbappend` (mosquitto-clients) | No new download, no new space on the device |
| Mosquitto source is already in `build/downloads` | `mosquitto-2.0.20.tar.gz` | A broker for host tests can be built as `mosquitto-native`, no download |
| No broker on the PC (only `mosquitto_sub`) | host | Tests use `mosquitto-native` (§10) |
| 29 tags in 5 groups: `sys` 4, `io` 8, `plc` 9, `meter1` 4, `modbus1` 4 | `GET /api/tags` | Group = text before the first dot |
| Status registers: SYS+42..49 and SYS+62.. are free | `mdcu_regmap.h` | MQTT status goes there, like DLMS and Modbus |
| Root file system: 80.8 MB free | `df` on the Pi | The publisher adds about 60 kB |

## 4. Parts

```
                               /etc/plc/mqtt.json (0600) + /etc/plc/mqtt/*.pem
 web IoT > MQTT  ──REST──►  plc-firmware ──writes, validates──┘   │ restart
                              GET /api/config/mqtt[/status]          ▼
 tag table + pool  ─────────────────────────────────────►  mqtt-publisher (new, own process)
 (libmdcu-pool, read only)                                   │  libmosquitto, normal priority
                                                             │  rules: periodic / bit / range
                                                             │  ring buffer 1024 (RAM)
 HMI IoT tab, Overview  ◄── MDCU_SYS_MQT_* (pool) ◄──────────┤
                                                             ▼
                                                     customer's MQTT broker
```

| Part | New or changed | What it does |
|---|---|---|
| `mqtt-publisher` recipe, `/usr/bin/mqtt-publisher` | new | Checks the rules, reads tags and registers, builds JSON, keeps the ring buffer, talks to the broker, writes its status to the pool. The only binary that links libmosquitto (same rule as libmodbus and Gurux) |
| `mqtt-common/mqtt_config.{c,h}`, `mqtt_rules.{c,h}` | new | Parses and checks `mqtt.json`; the trigger logic of §6 as pure functions (no I/O), so the host test drives it with made-up samples. Shared by the publisher and plc-firmware, like `dlms-common` |
| `plc-firmware` | changed | `GET/POST /api/config/mqtt`, `GET /api/config/mqtt/status`; writes the file, restarts the publisher. Password and key are never sent back (`passwordSet`, `keySet`) |
| `libmdcu-pool` `mdcu_regmap.h` | changed | `MDCU_SYS_MQT_*` status registers (§7.4). Shared layout change: bump `MDCU_VERSION`, rebuild all users |
| web `IoT > MQTT` page, Overview tile | changed | Settings, rule editor, topic preview, live status |
| HMI IoT tab, Overview row | changed | Real state from the pool via a small `mqtt_view.c`, never by linking libmosquitto |
| `packagegroup-miniplc` | changed | Adds `mqtt-publisher` (pulls `libmosquitto1`) |

The publisher runs at **normal priority** (nice 0), in the init order after
plc-firmware. It is not enabled until the user switches MQTT on.

## 5. Connection settings (`/etc/plc/mqtt.json`, mode 0600)

| Field | Default | Check |
|---|---|---|
| `enabled` | `false` | |
| `host`, `port` | `""`, 1883 (8883 with TLS) | host required when enabled; port 1..65535 |
| `clientId` | `flexidon-<last 6 of MAC>` e.g. `flexidon-801acf` | 1..64 printable, no spaces |
| `username`, `password` | empty | password write-only |
| `keepAliveSec` | 30 | 5..600 |
| `tls.enabled`, `tls.verifyServer` | `false`, `true` | verifyServer off only with an explicit warning on the page |
| `tls.caPem`, `tls.certPem`, `tls.keyPem` | none | stored as files in `/etc/plc/mqtt/`, mode 0600; key write-only |
| `baseTopic` | `flexidon/<clientId>` | no `+`, `#`, no leading or trailing `/` |
| `qos` | 1 | 0 or 1 |
| `rules` | §6.5 | 1..16 rules |

## 6. Publish rules

A **rule** says *what* to publish and *when*. Up to 16 rules; each one has its own
topic and is switched on or off on its own.

| Field | Meaning | Check |
|---|---|---|
| `name` | e.g. `energy`, `alarm_door` | 1..32 of `a-z 0-9 _ -`, unique; becomes the topic `<base>/data/<name>` unless `topic` is set |
| `topic` | optional own topic under `<base>/` | as `baseTopic` |
| `enabled` | on or off | |
| `data` | what to publish: a list of **tag ids**, **whole groups** (`meter1.*`) and **register ranges** (`R6000` count 10) | at least one item; max 64 tags and 256 registers per rule; message under 8 kB |
| `method` | `periodic`, `bit`, `leave_range`, `enter_range` | below |

### 6.1 Periodic

| Field | Range |
|---|---|
| `periodSec` | **1..3600** |
| `align` | `true`: publish on whole multiples of the period on the clock (every 60 s at :00, every 900 s at :00 :15 :30 :45), as meters and DCUs do. `false`: from when the publisher started |

Missed periods (e.g. the clock jumped after NTP sync) are not sent twice: the next
period simply follows.

### 6.2 Bit trigger

| Field | Meaning |
|---|---|
| `trigger` | a **bool tag** (`io.di1`, a PLC tag), **one bit of an integer tag** (`modbus1.status` bit 3), or **one bit of a register** (`R6100` bit 0) |
| `edge` | `rising` (0 to 1), `falling` (1 to 0) or `both` |

One publish per edge. The message says which edge (§7.2).

### 6.3 Value leaves a range

| Field | Meaning |
|---|---|
| `control` | a numeric tag or a register (u16, or i16, u32, i32, f32 over two registers) |
| `low`, `high` | e.g. 20 and 100; `low` < `high` |
| `hysteresis` | optional, default 0 (§6.6) |

Publish **once** when the control value goes from inside the range to **below
`low`** or **above `high`**. No further publish while it stays outside, even if it
jumps from below `low` straight to above `high`. The rule fires again only after
the value has come back inside.

### 6.4 Value enters a range

The same fields as §6.3. Publish **once** when the control value goes from outside
the range to **between `low` and `high`**. No further publish while it stays inside.
The rule fires again only after the value has been outside.

### 6.5 Default rules

When MQTT is switched on for the first time: one periodic rule per tag group that
exists (`sys`, `io`, `plc`, `meter1`, `modbus1`), every 10 s, aligned, each on
`<base>/data/<group>`. The user edits, removes or adds rules from there.

### 6.6 Exact behaviour (one place, tested in `mqtt_rules`)

| Topic | Rule |
|---|---|
| Inside / outside | **Inside** = `low ≤ v ≤ high`. **Outside** = `v < low` or `v > high`. With 20 and 100: 19.9 is outside, 20 is inside, 100 is inside, 100.1 is outside |
| Hysteresis `h` | To count as having *left*, the value must pass `low − h` or `high + h`; to count as *back inside*, it must be within `low + h .. high − h`. Stops a value that hovers at 100.0 / 100.1 from publishing every second. Default 0 = exactly as asked |
| Sampling | Triggers are checked **every 100 ms**. A bit pulse shorter than about 100 ms can be missed; a PLC should hold a trigger bit for at least 200 ms (or latch it and reset it later). Drivers update their tags slower than that anyway (Modbus, DLMS poll period) |
| Quality | An edge or crossing counts only between **two good samples** of the control value. If it turns bad or stale, the rule waits; when good again, the new value is the starting point and nothing is published for the gap. So a meter reconnecting does not send a false alarm |
| Start | After start or saving the settings (the publisher restarts), the first good value is the starting point. For `leave_range` / `enter_range`: **if that first value already meets the condition, publish once** (the subscriber learns the current situation); this holds even if the value was bad at start and turns good later. For `bit`: nothing until a real edge. A value that turns good again *after* a gap follows the Quality row: no publish |
| Flooding | At most **one publish per second per event rule**. Further triggers within that second are counted (`suppressed` in the message and on the status page), and the last state is published at the end of the second, so the final state is never lost |
| Order | Event messages and periodic messages share the same queue and buffer, in the order they were made |

## 7. On the wire

### 7.1 Topics (JSON mode)

| Topic | Retained | When | Payload |
|---|---|---|---|
| `<base>/status` | yes | on connect; last will on loss | `{"online":true,"fw":"1.1.0","ts":...}`; will: `{"online":false}` |
| `<base>/meta` | yes | on connect and when tags or rules change | every tag used by a rule: id, label, type, unit, access, description; and each rule's name, method and limits |
| `<base>/data/<rule>` | no | as the rule's method says | values, below |

`meta` plays the part of a Sparkplug birth certificate, so the Sparkplug mode later
is a second encoder, not a new publisher.

### 7.2 Data message

```json
{
  "ts": 1796976687021,
  "seq": 4711,
  "rule": "alarm_level",
  "cause": { "method": "leave_range", "control": "modbus1.level", "value": 104.2, "low": 20, "high": 100, "side": "high" },
  "values": {
    "meter1.voltage_l1": { "v": 231.4, "q": "good" },
    "meter1.current_l1": { "v": 4.12,  "q": "stale", "age": 12000 },
    "meter1.energy_imp": { "v": null,  "q": "bad", "reason": "no-connection" }
  },
  "registers": [ { "start": 6000, "words": [12, 0, 65535] } ]
}
```

- `ts`: milliseconds UTC when the values were read. `seq` counts messages over all
  rules, so a subscriber can see gaps.
- `cause`: `{"method":"periodic","periodSec":10}`, `{"method":"bit","trigger":"io.di1","edge":"rising"}`,
  or as above with `side` `low` / `high` (leave) or `inside` (enter). `suppressed: n`
  when §6.6 flooding applied.
- `v` is the scaled value (as `/api/tags/values`), `null` if the tag never had one.
  A bad or stale tag keeps its last value with `q` saying so (design 01, Q5).
- `registers`: one entry per range, raw 16-bit words, only if the rule has register ranges. Registers
  have no quality; prefer tags where one exists.
- If the clock has never been set (epoch before 2001), `ts` is `null` and the status
  shows "clock not set". NTP is already on the device.

### 7.3 Ring buffer (R4)

- 1024 entries in RAM; **one entry = one data message** (one rule firing once).
- While disconnected, every new message goes into the buffer. When full, the oldest
  is overwritten and `dropped` goes up.
- After reconnecting: first `status` and `meta`, then the backlog oldest first, at
  most 20 messages per second so the B+ and the link are not flooded; new messages
  queue behind it. A message leaves the buffer only when the broker has acknowledged
  it (QoS 1), so a connection lost in mid-backlog loses nothing.
- Size: messages are capped at 8 kB; worst case 8 MB, typical 1 kB each = 1 MB
  (about 360 MB available).
- How long it lasts: with the 5 default rules at 10 s, about 34 minutes; with one
  rule at 60 s, 17 hours. Event rules use an entry only when they fire.
- **Lost on reboot or power loss**, as agreed. Writing it to the SD card is a later option.

### 7.4 Status in the pool (`MDCU_SYS_MQT_*`, SYS+62..)

`FLAGS` (enabled, connected, clock not set), `ALIVE_SEC` (as DLMS: flags only
valid while recent), `SENT` u32, `BUFFERED` u16, `DROPPED` u32, `LAST_OK_SEC` u32,
`LAST_ERR` u16 (code: DNS, refused, auth, TLS, timeout). Per-rule counts (fired,
suppressed, last fired) go in a small status file in `/run`, read by plc-firmware
for `GET /api/config/mqtt/status`; the HMI reads the pool. The publisher also
publishes `mqtt.connected`, `mqtt.buffered`, `mqtt.dropped` as tags, so the PLC can
use them.

## 8. Timing (design 02 §4.4)

The publisher reads the pool at normal priority: trigger values every 100 ms (a few
tags), rule data only when a rule fires. The PLC scan never touches the pool. Risks
are CPU spikes: the TLS handshake on the ARM11 (expected about 0.5 to 1 s of CPU per
connect) and the backlog. Gate: `run_jitter_test.py` with 16 rules (periodic at 1 s,
bit triggers toggled by the PLC every 200 ms), a broker that drops the link every
10 s (handshakes), and a full backlog being sent. Pass: start at most 1 ms late,
0 missed.

## 9. Screens

- **Web `IoT > MQTT`**:
  - Connection: host, port, client id, login, keep-alive; TLS on/off, verify, upload
    CA, client certificate and key.
  - Rules: a table (name, method, summary such as "every 60 s" / "io.di1 rising" /
    "modbus1.level < 20 or > 100", data count, on/off, last fired). Editing a rule:
    pick the method, then only its fields; pick data from the tag list (by group or
    one by one) or enter register ranges; live topic preview; the current value of
    the trigger or control tag and whether the condition is met now.
  - Status: connected / connecting / error with the reason, sent, buffered x of 1024,
    dropped, last publish, per-rule fired and suppressed.
  - Save restarts the publisher.
- **Web Overview**: the MQTT tile from the status (Connected, Connecting, Error,
  Disabled), not a placeholder. OPC UA stays a placeholder.
- **HMI IoT tab**: tiles MQTT (state), BROKER (host:port), MESSAGES (sent), LAST UP
  (age), BUFFER (x of 1024, dropped), RULES (n active, last fired). Overview protocol
  row: real MQTT state. Read only, settings in the browser.

## 10. Steps

| # | Step | Test |
|---|---|---|
| 0 | `mosquitto-native` built from the downloaded source as the test broker; `mqtt-publisher` recipe skeleton | broker starts on the PC |
| 1 | `mqtt-common`: config parser and checks; `mqtt_rules` trigger logic | host unit test: every row of §6.6 (edges, 19.9 / 20 / 100 / 100.1, hysteresis, bad then good, start inside / outside, flooding, aligned periods, clock jump) |
| 2 | Publisher: connect, last will, status, meta, rules firing, data from tags and registers | host test against the broker with a test pool: topics, payloads, `cause`, quality, `seq` |
| 3 | Ring buffer, reconnect, backlog, QoS 1 acks, drop counting | host test: broker stopped for 100 and for 1500 messages, killed in mid-backlog; order, no loss up to 1024, `dropped` exact |
| 4 | Pool status registers (`MDCU_VERSION` bump), `mqtt.*` tags | pool test on PC and Pi |
| 5 | plc-firmware REST + restart | REST test on the Pi: save, bad rules rejected with the reason, password not returned |
| 6 | Web page (connection, rule editor, status) + Overview tile | browser check, `npm run build`, tarball |
| 7 | HMI IoT tab + Overview row | screen captures on the Pi |
| 8 | TLS: CA, verify, client certificate | broker on the PC with TLS; wrong CA and wrong key give clear errors |
| 9 | Timing gate (§8), `run_mqtt_test.py` end to end on the Pi: all four methods driven by a PLC program and the Modbus simulator, broker faults; docs (CLAUDE.md, PLAN.md, tests/README) | ALL PASS |

## 11. Risks

| Risk | Answer |
|---|---|
| A short trigger pulse is missed | 100 ms checks, documented; PLC holds or latches the bit |
| A value hovering at a limit floods the broker | Hysteresis per rule, and at most one publish per second per event rule |
| Clock wrong after a power cut, buffered data with wrong time | `ts: null` and "clock not set" until NTP or RTC sets it |
| Password in a file anyone with a shell can read | 0600, root only; no web login yet (open item in PLAN.md) means anyone on the LAN can change the broker |
| TLS handshake CPU on the B+ | measured in the timing gate; reconnect backs off 1, 2, 4 ... 60 s |
| Broker limits (message size, rate) | 8 kB cap, 20 msg/s backlog; error shown on the page |
| Pool layout change | `MDCU_VERSION` bump, all pool users rebuilt and redeployed together |

## 12. Decisions (all approved as recommended, 2026-12-11)

| # | Question | Recommended |
|---|---|---|
| 1 | MQTT library | **libmosquitto**: already on the Pi with OpenSSL, small, EPL-2.0/EDL-1.0 (permissive), mature. paho-mqtt-c is the alternative (needs a fetch from GitHub) |
| 2 | One ring-buffer entry = | **one data message (one rule firing once)**, not one tag value |
| 3 | Topics | **one topic per rule** (`<base>/data/<rule>`), retained `status` and `meta` |
| 4 | Periodic range and timing | **1..3600 s**, aligned to the clock by default |
| 5 | Range edges | **20 and 100 count as inside** (`low ≤ v ≤ high`); hysteresis optional, default 0 |
| 6 | Range rule at start | **Publish once** if the first good value already meets the condition; bit rules wait for a real edge |
| 7 | Trigger checks and flooding | **every 100 ms**; at most **one publish per second per event rule**, last state sent at the end of the second |
| 8 | Bad or stale control value | **no trigger** across the gap; restart from the next good value |
| 9 | Limits | **16 rules**, 64 tags and 256 registers per rule, 8 kB per message |
| 10 | Defaults | one periodic rule per tag group, every 10 s; QoS 1; TLS server check on |
| 11 | Test broker | **`mosquitto-native`** from the source already downloaded; no new download |
| 12 | Delivery order | Steps 0 to 9 as in §10, each committed when its test passes |

## 13. Results and what turned out differently

### Step 0: test broker and recipe skeleton, done 2026-12-11

- `mosquitto-native` builds from the cached sources with the network switched off
  (`BB_NO_NETWORK=1`), so nothing was downloaded.
- **Different:** `libwebsockets-native` 4.2.2 does not compile with the PC's newer
  gcc (`-Werror` on const and enum mismatches). The test broker does not need
  WebSockets, so `recipes-connectivity/mosquitto/mosquitto_%.bbappend` removes
  them for the native build only; the Pi's package is unchanged.
- **Different:** port 1883 on the PC is taken by a Mosquitto in Docker, so
  `tests/mqtt/broker.sh` uses **1884** by default (`PORT=` to change).
- `mqtt-publisher` recipe builds and links libmosquitto 2.0.20. Its step-0 mode
  `--hello HOST PORT BASE` was run on the Pi against the PC broker
  (192.168.137.10:1884): the retained `flexidon/step0/status` arrived live and as a
  retained message; a closed port gives "Connection refused" and an unknown host
  "Lookup error", both exit 1. Not yet in `packagegroup-miniplc` (no service until
  step 2).

### Step 1: settings and trigger logic, done 2026-12-11

- `mqtt-common/mqtt_config.{c,h}`: the whole document of §5 and §6 with every check;
  errors name the field (`rules[2].low: must be below high`). Tag names are checked
  for form only. Round trip document → settings → document is exact; the REST form
  leaves the password out and says `passwordSet`.
- `mqtt-common/mqtt_rules.{c,h}`: periodic, bit, leave and enter range, the
  once-per-second limit, register values. Pure functions, no clock and no I/O.
- `tests/mqtt/run_host_test.sh`: 123 settings checks and 89 rule checks, under the
  address and undefined-behaviour sanitizers, ALL PASS. Both files also compile for
  the Pi with `-Wall -Wextra -Werror`.
- **Different:** the §6.6 Start row also said "the control value turning good again",
  which contradicted the Quality row and decision 8. Corrected: only the first good
  value since start can publish at once; after a gap there is no publish.
- **Added:** a period on a whole boundary at start publishes at once (aligned rule
  started at exactly :00); otherwise the first periodic publish is at the first
  boundary after start, as §6.1 says.

### Step 2: the publisher, done 2026-12-11

- `mqtt-publisher` runs under the same supervisor as the other drivers
  (`driver_main`, which got an optional tick period: 100 ms here, the pollers keep
  250 ms). libmosquitto runs on **its own network thread** (`mqtt_link.c`), so DNS,
  connect timeouts or a dead broker never delay rule sampling; the main loop only
  samples, builds messages and hands them over.
- Every data message goes through the 1024-entry queue (`mqtt_queue.c`) and leaves
  it only when the broker acknowledges it; this is the buffer of §7.3, built now so
  nothing bypasses it. Step 3 tests outages, backlog and drops.
- `tests/mqtt/publisher_test.py` (in `run_host_test.sh`): the real publisher against
  the test broker with a test pool, 52 checks, under sanitizers: status and last
  will, retained meta (units, types, full topics, no password), periodic aligned to
  whole seconds and 1 s apart, `seq`, good / stale / bad with reason and last value,
  text and array tags, register ranges, bit triggers (tag both edges, register bit
  rising only), leave and enter range (limits, once only, start), a float trigger
  that never fires, the once-per-second limit (8 edges in 1 s: 3 messages, the rest
  counted, last state kept), a republished tag table (new tag in meta and data), a
  killed worker (will "offline", restart, publishing again) and a clean stop
  (publishes "offline" itself). Stable over three runs.
- On the Pi against the PC broker: real `sys`, `plc`, `io` tags and pool registers
  arrived; the range rule fired at start (CPU 47 °C above a 40 limit). About 6 % CPU
  with 6 rules (4 messages/s plus events). PLC lateness over 60 s with the publisher:
  nothing above 300 µs, the same as 60 s without it.
- **Different:** `registers` is a list (one entry per range), not one object; meta
  also carries `fw` and each rule's `fullTopic`.
- **Found, not caused by MQTT:** `run_jitter_test.py` in its default mode runs its
  probe at priority 80 while the real PLC keeps running at priority 80, so each run
  makes the real PLC start up to about 1.3 ms late (the PLC records lateness also in
  Stop). Two runs earlier on 2026-12-11 left about 6,000 such scans in the PLC
  statistics. **Fixed** the same day: the probe runs now stop plc-runtime and start it
  again in its saved mode; the PLC came back in Run with a worst start of 174 µs, and
  the probe itself improved (worst 155 µs instead of about 250 µs).

### Step 3: buffer and outages, done 2026-12-11

- `tests/mqtt/outage_test.py` (in `run_host_test.sh`) drives the real link and queue
  (`host/link_tool.c`) against the test broker, which is stopped, restarted and
  killed. The subscriber keeps a stored session and the broker saves its state, so
  anything missing was lost by the publisher. 36 checks: 20 messages/s at most; 100
  messages during an outage all arrive, in order, after `status` and `meta`; 1500
  messages: exactly 476 dropped, the newest 1024 arrive in order (51 s at 20/s);
  broker killed after 100 of 300 backlog messages: none lost, in order; reasons
  `lost` / `refused` / `timeout`; a clean stop publishes `offline`.
- `mqtt_queue_test.c`: the queue on its own, 22 checks (out-of-order acks, requeue,
  dropping a message in flight, wrapping, 8 kB payloads).
- **Changed:** the connect is now non-blocking (`mosquitto_connect_async`). Before, a
  broker address that never answers held the network thread in the kernel's connect
  for about 2 minutes, and a stop waited for it. Now such a broker gives up after the
  keep-alive with the reason `timeout`, and a stop takes 0.1 s. Only a name lookup
  can still block; the stop then does not wait for the thread.

### Step 4: status in the pool, done 2026-12-11

- `MDCU_SYS_MQT_*` at SYS+62..77 (`mdcu_regmap.h`): flags (enabled, connected, clock
  not set), connected, last error code, rules on, alive, sent, buffered, dropped,
  last acknowledged, last fired. Written twice a second; alive 0 and flags 0 on a
  clean stop.
- Tags `mqtt.connected`, `mqtt.sent`, `mqtt.buffered`, `mqtt.dropped` (published by
  plc-firmware, written by the publisher, stale after 5 s if it stops). `mqtt` is a
  reserved device name now, like `sys`, `plc`, `io`.
- Per-rule counts (fired, suppressed, last fired, tags) and the connection state in
  `/run/mqtt-publisher.json`, for REST.
- **Different:** no `MDCU_VERSION` bump. Only register addresses were added; the
  shared-memory layout is unchanged, so nothing else has to be rebuilt together.
- Host test: 13 more checks in `publisher_test.py` (registers, tags, status file,
  counters, stop, MQTT off); 65 in all.

### Step 5: REST, done 2026-12-11

- `plc-firmware` `api/rest_mqtt.c`, using the publisher's own parser
  (`mqtt-common/mqtt_config.c`): `GET /api/config/mqtt` (no password, `passwordSet`;
  before the first save the suggested rules of §6.5 from the tag groups that exist,
  the default client id and base topic, and the limits), `POST` (400 with
  `"rules[0].low: must be below high"` and the like; saves mode 0600; no `password`
  key keeps the stored one, `""` clears it; restarts the publisher),
  `GET /api/config/mqtt/status` (the status file while the publisher is alive, else
  off / stopped from the settings).
- `mqtt-publisher` is in `packagegroup-miniplc` and installed on the Pi
  (init script, start 93); without settings it runs and reports "off".
- `tests/mqtt/run_mqtt_api_test.py` on the Pi with a broker on the PC: 34 checks,
  ALL PASS (refusals, file mode, password handling, restart on save, data at the
  broker, status / registers / tags agree, broker stopped and back, switched off).
- **Found and fixed during the test:** a settings struct of about 70 kB on a web
  server thread's stack crashed plc-firmware on the first GET.

### Step 6: web page, done 2026-12-11

- `IoT > MQTT` (`pages/Mqtt.jsx`, `api/mqtt.js`, `domain/mqtt.js`): broker settings
  (password write-only, "remove the stored password"), live status (state with the
  reason, sent, last sent, dropped, connects, buffer x of 1024 as a bar, client id and
  base topic, a warning when the clock is not set), and the rules table (method,
  when, data, full topic, sent, merged, last) with on/off, edit, delete.
- Rule editor: the method's fields only; trigger and control from the tag list or a
  register (bit, type), with the tag's live value and quality and, for ranges,
  whether it is inside now; data as whole groups or single tags (with a filter) and
  register ranges; topic with the full-topic preview; the same checks as the device
  before Add. The device's own answer is shown on Save.
- Before the first save the page shows the suggested rules and says so.
- Overview: the MQTT tile is live (Connected · n rules · waiting messages, or the
  error, or not shown while MQTT is off). OPC UA stays a placeholder.
- Checked in the browser on the Pi: settings saved from the page, connected to the
  PC broker, a "leaves a range" rule made in the editor (sys.cpu_temp 20..40)
  published `side: "high", start: true` at once; Overview tile green.

### Step 7: touchscreen, done 2026-12-11

- IoT tab (`miniplc-hmi` `mqtt_view.c`, read only): MQTT (state, the reason when it
  fails), BROKER (host:port, base topic), MESSAGES (sent), LAST UP (age and time of
  the last acknowledged message), BUFFER (x / 1024, dropped), RULES (n active, last
  fired). State from the pool (only while the publisher's alive stamp is recent),
  broker and topic from the settings file via `mqtt-common`.
- Overview protocol row: MQTT with its real state while switched on (Connected,
  Connecting, the error, Not running); the placeholder is gone.
- Screen captures on the Pi: connected to the PC broker (106 sent, 0 / 1024, 6 rules)
  and with the broker stopped (red Error, "Link lost", buffer 15 / 1024 and rising,
  sent unchanged).

### Step 8: TLS, done 2026-12-11

- Files in `/etc/plc/mqtt/` (0700; files 0600): `ca.pem`, `cert.pem`, `key.pem`. Sent as
  PEM text in `tlsFiles` of `POST /api/config/mqtt` (`""` removes, left out keeps);
  checked before anything is written (PEM markers, 32 kB, no pass phrase, certificate
  and key together). `GET` only says which are stored; the key is never sent back.
- No CA of our own: the system store (`/etc/ssl/certs`, ca-certificates).
  "Check the broker" off: encrypted but not authenticated; the page warns.
- Reasons in words, from libmosquitto's and OpenSSL's log lines (and the TLS session's
  verify result): broker certificate not trusted, not for this host name, expired, not
  valid yet (clock), the broker wants a client certificate, key does not match the
  certificate, TLS against a plain port. Unusable files (certificate without key): not
  even tried, said so.
- The publisher links libssl/libcrypto only to read why a check failed.
- Tests: `tls_test.py` (PC, 14 checks); `run_mqtt_api_test.py` on the Pi now 53 checks
  with TLS to a PC broker (CA, wrong CA, client certificate, removed files).

### Step 9: timing gate, end to end, docs, done 2026-12-11

- `run_jitter_test.py` with the publisher sending 6 messages a second (each rule: all
  tags plus 256 registers, about 1.4 kB): probe mode all loads ALL PASS, worst start
  0.17 ms; real plc-runtime 2 minutes, broker stopped halfway (250 buffered): worst
  start 0.28 ms, 0 missed.
- `run_mqtt_test.py` on the Pi, 34 checks: Modbus simulator -> `modbus1.*`, a PLC
  program -> `plc.trig`; periodic, bit (rising only), leave and enter range (start
  message, no second message on a jump from high to low, §6.3); broker stopped during
  events: buffered, then in order with no gap in `seq`; device gone: values bad with
  the last value kept, no range event for the gap; worker killed: restarted, messages
  go on; PLC: no missed cycle.
- Found and fixed: after a reconnect, a QoS 1 message that was in flight arrived twice
  (libmosquitto resends it itself, and the buffer requeued it as well). Now only QoS 0
  is requeued. mqtt-publisher r6 (0.9.0).
- Docs: CLAUDE.md, PLAN.md, tests/README.

