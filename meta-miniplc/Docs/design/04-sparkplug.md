# Design 04: Sparkplug B (MQTT, alongside JSON)

| | |
|---|---|
| Status | **APPROVED 2026-12-11**, all recommendations in §12 accepted; JSON and Sparkplug B run at the same time, each on its own connection (user). **Changed 2026-12-12 (user): each has its own broker and is a service of its own**, §4, §5, §9, decision 2. A real Ignition SCADA (MQTT Engine) is available on the LAN for step 9 |
| Builds on | Design 03 (MQTT publisher, done), design 01 (tags), 02 (timing gate); `feature/plc` at `552b609` |
| Source | `requirement.docx` §5.2 and §6.2: the tag pool is an on-device Unified Namespace; "adding Sparkplug B north-bound plugs straight into customers' existing UNS" |
| Spec | Eclipse Sparkplug 3.0.0 (topics, birth / death, sequence numbers, rebirth, primary host STATE) |
| Not in scope | Writes from MQTT (DCMD / NCMD that change values), templates (UDTs), Sparkplug A, being a host application, history on the SD card |

## 1. Goal

A SCADA or UNS that speaks Sparkplug B (Ignition with MQTT Engine, HiveMQ, Chariot,
Node-RED with a Sparkplug node, Litmus, ...) discovers the FlexiDon and all its tags
by itself, with type, unit and quality, and gets every change, without anyone
typing topics or JSON paths.

Done means:

1. On IoT > MQTT > Sparkplug B the user enters its broker, switches it on, next to JSON or
   instead of it, sets the group id (and optionally the primary host), saves, and the device appears in
   the host application as an edge node with its devices and metrics. JSON publishing
   goes on unchanged if it is on.
2. Births (NBIRTH, DBIRTH) carry every published tag (the tags of the publish rules): name, datatype, unit, quality,
   value. NDATA / DDATA follow as the publish rules say (§7.3).
3. Loss of the device or the publisher shows up at once (NDEATH as last will, matching
   `bdSeq`); devices that stop answering go stale (quality), not silent.
4. The host can ask for a rebirth (`Node Control/Rebirth`) and gets one. Nothing else
   from MQTT changes the device (R3 of design 03 stays).
5. A broker outage loses nothing up to 1024 messages; the backlog arrives after the new
   births, marked historical, with its original timestamps.
6. Broker, TLS, buffer, status, screens and the timing gate work as in design 03, for
   each payload on its own: a problem on one connection does not hold up the other.

## 2. Requirements

| # | Requirement | Source |
|---|---|---|
| S1 | Sparkplug B 3.0 payloads (protobuf) and topic namespace `spBv1.0/<group>/<type>/<node>[/<device>]` | requirement.docx §6.2 |
| S2 | JSON and Sparkplug B at the same time; **each with its own broker, login and certificates** (the same broker in both is allowed); one program, two services | user 2026-12-12 (was: one shared broker) |
| S2a | Each payload on its own connection, with its own last will, buffer and status | MQTT: one last will per connection (§3) |
| S3 | Every metric with datatype, unit and quality; a bad or stale tag never looks good | design 01 |
| S4 | NBIRTH / NDEATH with `bdSeq`, `seq` 0..255, rebirth on request | Sparkplug spec |
| S5 | Report by exception | Sparkplug practice |
| S6 | Publish only; the only command obeyed is Rebirth | design 03 R3 |
| S7 | No new download for the device build; licence stays permissive | project rule |
| S8 | Does not delay the PLC scan | design 02 §4.4 |

## 3. What exists today

| Finding | Where | Effect |
|---|---|---|
| Publisher with connection, TLS, last will, QoS 1 acks, 1024 ring buffer, status in the pool | `mqtt-publisher` (design 03) | Reused as is; Sparkplug is a second encoder plus birth/death handling |
| Buffer entries are finished payloads (topic + bytes) | `mqtt_queue.c` | Sparkplug needs `seq` at send time (§7.4): a small change |
| Tag table gives id, type, unit, quality, age, description | `mdcu_tag.h`, `mqtt_source.c` | Everything a birth needs is there |
| Tag ids are `<group>.<name>`; groups `sys`, `io`, `plc`, `mqtt`, `meter1`, `modbus1` | tag registry | Groups map to edge node and devices (§6) |
| No protobuf library on the device or the PC; `protobuf-c` and `nanopb` recipes exist in meta-oe but their source is not downloaded | `meta-openembedded`, `build/downloads` | §12 decision 1 |
| One MQTT connection has one last will | MQTT 3.1.1 | JSON needs `{"online":false}`, Sparkplug needs NDEATH: two connections (§12 decision 2) |
| The broker link is written for one connection (static state in `mqtt_link.c`) | `mqtt_link.c` | Becomes an object the publisher creates once per payload (step 1) |
| SYS+80.. of the pool are free | `mdcu_regmap.h` (MQTT JSON uses SYS+62..77) | Sparkplug status at SYS+80..95, same layout; no layout change, no `MDCU_VERSION` bump |
| The publisher does not subscribe to anything | design 03 R3 | Rebirth (and the optional primary host) need two subscriptions |

## 4. Parts

```
 web IoT > MQTT > JSON ────────REST──► plc-firmware ──► /etc/plc/mqtt.json ──► restart
 web IoT > MQTT > Sparkplug B ─REST──►      "       ──► /etc/plc/sparkplug.json ──► restart
                                                          (each only its own service)
 tag table + pool ──┬──► mqtt-publisher               JSON: rules + encoder (design 03)
                    │       └─ client <id>            will {"online":false}, ring buffer 1024
                    │             ▼
                    │          broker A ◄──► SCADA / Node-RED (JSON)
                    │
                    └──► mqtt-publisher --sparkplug   spb_encode.c + spb_node.c: bdSeq, seq, births,
                            └─ client <id>-spb        by exception, rebirth, primary host STATE;
                                  ▼                   will NDEATH, ring buffer 1024
                               broker B ◄──► Sparkplug host application
```

Two services because a save must not disturb the other side: settings are read at start
and a save restarts the service, so one process would drop both connections and lose the
other's waiting messages. It also keeps a crash on one side away from the other.

| Part | New or changed | What it does |
|---|---|---|
| `spb_encode.{c,h}` | new, in `mqtt-publisher` | Protobuf writer for the Sparkplug `Payload` message (varints, length-delimited fields), and a reader just big enough for NCMD (`Node Control/Rebirth`). About 400 lines, no library (§12 decision 1) |
| `spb_node.{c,h}` | new | Topic names, `bdSeq` (kept in `/etc/plc/sparkplug_bdseq`), `seq`, alias table, births, change detection, rebirth, primary host |
| `mqtt_link.c` | changed | **One object per connection** (`mql_t`) instead of static state: each with its own network thread, buffer, backoff, certificates and status. Will can be binary (NDEATH); subscribe (NCMD, STATE) with incoming messages handed to the publisher |
| `mqtt_queue.c` | changed | One queue per link; entries may leave `seq` to send time (§7.4) |
| `mqtt_publisher_main.c` | changed | JSON, or with `--sparkplug` the edge node; own settings, status file (`/run/mqtt-publisher.json`, `/run/sparkplug-publisher.json`) and liveness stamp; init scripts `mqtt-publisher` and `sparkplug-publisher` |
| `mqtt-common/mqtt_config` | changed | Two documents, one set of broker fields and checks (§5) |
| `libmdcu-pool` `mdcu_regmap.h` | changed | `MDCU_SYS_SPB_*` at SYS+80..97, same layout as `MDCU_SYS_MQT_*`, with its own liveness stamp (unused registers, no `MDCU_VERSION` bump) |
| tag registry | changed | `mqtt.spb_connected`, `mqtt.spb_sent`, `mqtt.spb_buffered`, `mqtt.spb_dropped` next to the JSON ones |
| `plc-firmware` REST | changed | `/api/config/sparkplug` and `.../status` next to `/api/config/mqtt` (state, reason, counters, `bdSeq`, births, rebirth requests, primary host) |
| web | changed | IoT Protocols > MQTT > JSON and Sparkplug B, two pages with the same broker card; metric preview; status per page |
| HMI IoT tab, Overview | changed | Both states (§9) |

## 5. Settings

JSON keeps `/etc/plc/mqtt.json` (design 03) unchanged. Sparkplug B has
`/etc/plc/sparkplug.json` (0600), missing = off, and its certificates in
`/etc/plc/sparkplug/`:

| Field | Default | Check |
|---|---|---|
| `enabled` | `false` | Sparkplug B on or off; needs a `host` |
| `host`, `port`, `username`, `password`, `keepAliveSec`, `tls` | as in design 03 | the same checks, own values |
| `clientId` | `flexidon-801acf-spb` | 1..64; refused if JSON is on with the same id on the same broker (it would keep dropping one of them) |
| `groupId` | `"flexidon"` | 1..64, no `/ + #` |
| `edgeNodeId` | `flexidon-801acf` | 1..64, no `/ + #`, unique in the group |
| `primaryHostId` | `""` (none) | if set: births only while that host is online (§7.5) |
| `rules` | one rule `changes`: periodic every 1 s on the clock, every tag (`"*"`) | up to 16 publish rules (§7.3); at least one when Sparkplug is on |

The old keys `minIntervalMs`, `deadbands` and `groups` (tag groups to publish) are ignored:
the rules choose the tags, any tag of the pool, `mqtt.*` included; a file without `rules` gets the
default rule.

A rule is a JSON rule (design 03) without `topic` and without `data.registers`: `name`,
`enabled`, `method` and `data.tags` (tag ids, `"group.*"`, or `"*"` for every tag), plus
per method:

| `method` | Fields | Sends |
|---|---|---|
| `periodic` | `periodSec` 1..3600, `align` (on the clock) | every period, its tags as they are now, changed or not |
| `bit` (Trigger bit) | `trigger` (tag or register, optional `bit`), `edge` rising / falling / both | its tags as they are now on that edge, at most once per second |
| `leave_range` | `control` (tag or register with `type`), `low`, `high`, `hysteresis`, as JSON | its tags once when the value goes below low or above high; again only after it came back |
| `enter_range` | as `leave_range` | its tags once when the value comes back inside (also at start if it starts inside) |

No QoS and no base topic: Sparkplug fixes both.

## 6. Mapping

**Edge node** = the FlexiDon. **Devices** = the field devices.

| Tag group | Sparkplug | Example metric |
|---|---|---|
| `sys`, `io`, `plc` (the box itself) | node metrics | `sys/cpu_temp`, `io/di1`, `plc/count` |
| `meter1`, `modbus1`, ... (one per configured device) | one device each | device `meter1`, metric `voltage_l1` |
| `mqtt` | not published (it describes the link it would travel on) | |

Node metrics always include `bdSeq` (UInt64) and `Node Control/Rebirth` (Boolean, false).

| Tag | Sparkplug metric |
|---|---|
| type BOOL, U16, I16, U32, I32, F32, F64, STRING | Boolean, UInt16, Int16, UInt32, Int32, Float, Double, String |
| value | value, or `is_null` if the tag never had one |
| unit | property `engUnit` (String) |
| description | property `Documentation` (String), births only |
| quality good / stale / bad | property `Quality` (Int32): 192 good, 0 bad (the OPC-style codes Ignition reads); the code for stale is to be confirmed against a real host in step 8, until then stale is sent as bad with the reason in `Documentation` |
| age | metric `timestamp` = when the value was read (ms UTC) |
| alias | births carry name + alias; DATA carries the alias and the datatype, no name. The datatype in DATA is a spec 3.0 SHOULD NOT, but Ignition's MQTT Engine drops DATA without it (found 2026-12-17: its tags updated only on a rebirth) |

Registers without a tag are not published in Sparkplug mode (no type, no quality); make
a tag for them.

## 7. On the wire

### 7.1 Topics

| Message | Topic | QoS / retain | When |
|---|---|---|---|
| NBIRTH | `spBv1.0/<group>/NBIRTH/<node>` | 0, no (spec) | after connect (and the primary host online), on rebirth, when the tag list changes |
| DBIRTH | `spBv1.0/<group>/DBIRTH/<node>/<device>` | 0, no | after NBIRTH, one per device |
| NDATA / DDATA | `.../NDATA/<node>`, `.../DDATA/<node>/<device>` | configured QoS (1), no | by exception (§7.3) |
| DDEATH | `.../DDEATH/<node>/<device>` | 0, no | a device is removed from the settings (tags gone); a device that stops answering stays born, its metrics turn stale / bad |
| NDEATH | `.../NDEATH/<node>` | last will, QoS 1; also sent before a clean stop | carries the `bdSeq` of the NBIRTH it closes |
| NCMD | `.../NCMD/<node>` (subscribed) | | only `Node Control/Rebirth = true` is obeyed; anything else is logged and ignored |
| STATE | `spBv1.0/STATE/<primaryHostId>` (subscribed, if set) | | `{"online":true|false,"timestamp":...}` (3.0 JSON) |

### 7.2 Sequence numbers

`seq` 0..255 over all NBIRTH / DBIRTH / NDATA / DDATA of one session, NBIRTH = 0.
`bdSeq` 0..255, one up per connect attempt, kept in a file so a restart does not repeat it.

### 7.3 Publish rules (the four JSON methods)

The births carry only the tags of the enabled publish rules (changed by the user
2026-12-17; before, every tag of the chosen groups); a trigger or control tag only if
a rule sends it. What goes into DATA is decided by
the publish rules, checked every 100 ms (as the trigger checks of design 03):

- **Periodic**: when the period is due, each of its tags is sent as it is now, changed or
  not (a host sees the timestamp move even when the value does not).
- **Trigger bit**: on the chosen edge of its bit (sampled like a JSON `bit` rule: only between
  two good samples), each of its tags is sent as it is now. At most once per second; edges
  in between are merged into the next.
- **Value leaves / enters a range**: the same sampling as JSON (design 03 §6.6:
  hysteresis, a bad value forgets the zone, `enter_range` fires at start if the first good
  value is inside); each of its tags is sent as it is now, at most once per second. A start
  event before the first connect goes out after the births, marked historical.

A bad or stale tag is sent with its last value and Quality 0 each time one of its rules
fires; the Quality property is left out while a tag stays good.

A tag in several rules goes out whenever any of them sends it. Everything of one node / device in one tick goes in one NDATA / DDATA. The
status file and `GET /api/config/sparkplug/status` count per rule how many ticks it put
tags into DATA (`rules[].fired`, `lastMs`, `metrics`).

### 7.4 Outage and buffer

- Each connection has its own 1024 ring buffer, its own reconnect backoff and its own
  status. A broker that refuses one client id (e.g. an ACL that allows only `spBv1.0/#`
  for it) does not stop the other.
- While disconnected, DATA messages go into the same 1024 ring buffer, with every metric
  marked `is_historical` and its original timestamp.
- After reconnecting: NBIRTH and DBIRTHs with the current values first (`seq` restarts at
  0), then the backlog oldest first, then live DATA. The buffered entries get their `seq`
  at send time: protobuf allows fields in any order, so the entry holds the payload
  without `seq`, and the field is written in front when it is sent.
- Aliases stay the same as long as the tag list does; if the tag list changes while data
  is buffered, the backlog is dropped and counted (the host could not decode it).

### 7.5 Primary host (optional)

With `primaryHostId` set, births wait until that host's STATE says online, NDEATH +
reconnect is done when it goes offline (spec 3.0 §"Edge Node Session Establishment"), and
DATA in between is buffered. Without it the node births at once.

## 8. Timing

The same as design 03: normal priority, pool read every 100 ms for the published tags
(about 30 today, up to a few hundred later), encoding only on change. With both on there
are two network threads and, with TLS, two handshakes after an outage (the backoffs are
staggered so they do not happen in the same second). Births are the big
messages (all metrics with properties, about 40 bytes each). Gate: `run_jitter_test.py`
with **JSON and Sparkplug both on** (JSON: the 6 x 1 s rules of design 03 step 9;
Sparkplug: all tags changing every scan, rebirth requested every 5 s), TLS, broker
dropped every 10 s. Pass: start at most 1 ms late, 0 missed.

## 9. Screens

- **Web IoT Protocols > MQTT** is a group with two pages, each with its own Enabled switch,
  Save and status card. **JSON**: broker and rules as in design 03. **Sparkplug B**: its
  broker first, then group id, edge node id, primary host, a preview of what
  the host will see, and the publish rules (the editor of the JSON page, tags only). Status: state and reason, sent,
  buffered, dropped, `bdSeq`, births, rebirth requests, primary host state.
- **Web Overview**: a tile for each one that is switched on.
- **HMI IoT tab**: top row JSON, bottom row Sparkplug B: state (with rules or metrics),
  broker (with the topic), messages sent (with waiting / dropped or the time of the last).
  Overview row MQTT: the worse of the two, naming the one that fails.

## 10. Steps

| # | Step | Test |
|---|---|---|
| 0 | `spb_encode`: protobuf writer for Payload / Metric / PropertySet, reader for NCMD | host unit test against fixed byte strings worked out by hand from the spec, and a Python decoder written separately in the test (no library) |
| 1 | **Two links**: `mqtt_link` as an object, two in one process; `json.enabled`; status per link (pool SYS+80.., tags, status file) | design 03 host tests again (publisher, TLS, outages) for the JSON link; a second link to the same broker in parallel: both connected, an outage of one client id leaves the other sending, both stop cleanly |
| 2 | Settings: `sparkplug` block, checks; REST passes them through | config test, REST test |
| 3 | Session: topics, `bdSeq` file, NBIRTH / DBIRTH from the tag table, NDEATH as will and on stop, `seq` | host test with the test broker and the test pool: births complete, types, units, quality, aliases, will on kill |
| 4 | By exception: change detection, deadbands, min interval, quality changes | host test with tags changed by `pool_tool` |
| 5 | Rebirth (NCMD), tag list change -> new births, device removed -> DDEATH, other commands ignored | host test |
| 6 | Outage: backlog after births, `is_historical`, `seq` at send time, dropped on tag change | outage test as design 03 step 3 |
| 7 | Primary host STATE | host test with a fake host publishing STATE |
| 8 | Web (JSON and Sparkplug B switches, Sparkplug section, preview, status per payload) + Overview; HMI | browser check (each alone, both on, one failing), screen captures |
| 9 | Timing gate with both on, end to end on the Pi with both on (Modbus simulator and a PLC program; JSON checked as in design 03, Sparkplug with the test decoder; broker faults), docs | ALL PASS |

## 11. Risks

| Risk | Answer |
|---|---|
| Our own protobuf writer has a bug no one notices because our own decoder shares it | The test decoder is written separately, from the spec, and fixed byte strings are checked by hand; optionally also checked with a real Sparkplug host (§12 decision 8) |
| Hosts differ in what they read (quality property, units) | Use the conventions Ignition uses (`Quality` 192 / 0, `engUnit`); listed in §6 so it can be changed in one place |
| Floating values (CPU temperature) change every scan and flood the broker | DATA only by the publish rules: a period (1 s at least) or an event (at most once per second) |
| A device with hundreds of metrics makes a large birth | 64 kB limit per birth (the 8 kB JSON limit does not apply to births); measured in step 2 |
| A host sends rebirth in a loop | at most one rebirth per 5 s |
| `bdSeq` file on the SD card written on every connect | one small write per connect, not per message |
| Making the link an object breaks what design 03 tested | step 1 reruns every design 03 host test before any Sparkplug code is added |
| Two connections double the TLS handshake CPU after an outage | backoffs staggered; measured in the timing gate |
| Two buffers: memory | Sparkplug DATA is capped at 8 kB like JSON and births are never buffered, so each buffer is at most 8 MB (typically about 1 MB); about 360 MB is free |

## 12. Decisions (all approved as recommended, 2026-12-11)

| # | Question | Recommended | Alternatives |
|---|---|---|---|
| 1 | Protobuf | **Own small writer and NCMD reader** (`spb_encode.c`, about 400 lines): no download, no new library, Sparkplug uses only a small part of protobuf | `nanopb` or `protobuf-c` from meta-oe (source download needed, plus generated code from the Tahu `.proto`, EPL-2.0) |
| 2 | JSON and Sparkplug together? | **Both at the same time, each on its own connection** (client ids `<id>` and `<id>-spb`), each switched on or off on its own (user 2026-12-11). **Own broker, login and certificates for each, saved separately, two pages (user 2026-12-12)** | One payload at a time (simpler, one connection); one shared broker (built first in steps 1 to 7, then changed) |
| 3 | Mapping | **Edge node = the FlexiDon (`sys`, `io`, `plc` as node metrics); one device per field device (`meter1`, `modbus1`, ...)** | Everything as node metrics (no devices); or one device per tag group including `io` and `plc` |
| 4 | What is published | ~~Report by exception, every published tag, min interval 1 s, optional deadband per tag~~ **Changed by the user 2026-12-17: publish rules with exactly the four JSON methods (periodic, trigger bit, value leaves / enters a range), no deadband; settings without rules get rule `changes`, periodic 1 s, every tag** | Keep the four JSON rule methods in Sparkplug mode too |
| 5 | Commands | **Obey `Node Control/Rebirth` only**; log and ignore everything else (no writes, design 03 R3) | Also `Node Control/Reboot` / `Next Server` (not now) |
| 6 | Primary host | **Optional setting**, off by default | Always required (some sites want it); never |
| 7 | Quality | **Property `Quality` Int32: 192 good, 0 bad; stale code confirmed in step 8** | Sparkplug 3.0 has no standard quality field; hosts other than Ignition may ignore it |
| 8 | Check against a real host | **Ignition on the user's Windows PC** (MQTT Engine) in step 9, besides the test decoder | Install a host on the PC (needs a download, your permission) |
| 9 | Registers without a tag | **Not published** in Sparkplug mode | As UInt16 metrics `registers/<n>` |
| 10 | Delivery | Steps 0 to 9 as in §10, each committed when its test passes | |

## 13. Results and what turned out differently

### Step 0: protobuf encoder, done 2026-12-11

- `mqtt-publisher/files/spb_encode.{c,h}`: writer for Payload, Metric (all value
  types the tags use, `is_null`, `is_historical`, alias, timestamp) and PropertySet
  (`engUnit`, `Quality`, `Documentation`); NCMD reader that finds
  `Node Control/Rebirth` by name or alias and names any other metric for the log.
  About 330 lines, no library.
- `tests/mqtt/host/spb_encode_test.c`: 23 checks against byte strings worked out by
  hand (varints, every value field, signed values as 32-bit two's complement,
  properties, NCMD by name and alias, cut-short and bad wire types).
- `tests/mqtt/spb_decode.py`: decoder written separately from the field list (also
  builds NCMD payloads for later tests). `spb_check.py`: the C output decoded by it
  (15 metrics, every type), Python NCMD payloads read by C, 3000 random payloads
  without a crash under the sanitizers; 28 checks.
- Two of my own hand-worked lengths were wrong at first (the test caught them, the
  encoder was right).


### Steps 1 and 2: two links, settings, done 2026-12-11

- `mqtt_link` is now an object (`mql_t`): its own client id, last will, 1024 queue,
  backoff, TLS and status. After each connect the queue is held until the owner has
  sent what must come first (JSON: retained status and meta; Sparkplug: births) and
  calls `mql_release()`. `on_message` (for NCMD and STATE) only hands the message
  over; `on_send` lets Sparkplug put `seq` in at send time. A second link waits
  0.5 s more on every reconnect, so the two do not retry together.
- The JSON side works as before (all design 03 tests unchanged). `link_tool` runs
  two links; `links_test.py` (21 checks): both to one broker, then link 2's broker
  stopped for 5 s while link 1 keeps sending 50 messages in order and never
  reconnects, link 2 buffers 50 and sends them in order afterwards, the two
  reconnects at least 0.3 s apart, both "offline" on a clean stop.
- Settings: `json.enabled` (missing = on) and the `sparkplug` block as in §5, with the
  checks there; JSON or Sparkplug must be on when MQTT is on, rules only needed with
  JSON on, `sparkplug.clientId` must differ from `clientId`, and a client id with
  `/ + #` needs an explicit `edgeNodeId`. 38 new settings checks (161 in all).
- REST GET adds `defaults.sparkplugClientId / edgeNodeId / groupId / minIntervalMs`
  and `tagGroups` (without `mqtt`). `run_mqtt_api_test.py` 60/60 (5 new refusals),
  `run_mqtt_test.py` 34/34 on the Pi with the new link code. Pool `MDCU_SYS_SPB_*` at
  SYS+80..94 and the tags `mqtt.spb_connected / spb_sent / spb_buffered / spb_dropped`.
- Found on the way: `run_mqtt_api_test.py` assumed `/etc/plc/mqtt` starts empty; with
  the user's client certificate there, "certificate without key" was accepted. The
  test now empties the directory after its backup and restores it at the end.
- Sparkplug DATA will use QoS 0 (the spec's choice), not the JSON QoS: libmosquitto
  resends unacknowledged QoS 1 messages itself after a reconnect, with the `seq` they
  had, which would break the sequence the host checks. The cost: DATA written in the
  seconds before a dead link is noticed is lost, as the spec accepts (the host asks
  for a rebirth when `seq` jumps).

### Steps 3 to 7: session, by exception, rebirth, outage, primary host, done 2026-12-11

One module (`spb_node.c`, about 600 lines) and one test (`tests/mqtt/spb_test.py`, 66
checks, the real publisher against the test broker and test pool, read with
`spb_decode.py`), so the five steps went in as one commit.

- **Session (3).** `bdSeq` one up per connect attempt, set as the NDEATH will (QoS 1)
  just before each connect by a new link hook; kept in `/etc/plc/mqtt_bdseq`, not in
  `/etc/plc/mqtt/` as first planned: that directory holds exactly the TLS files REST
  manages. NBIRTH: `bdSeq`, `Node Control/Rebirth` (alias 1), node metrics; DBIRTH per
  device; seq from 0. Births and DATA QoS 0. A worker killed with -9: the broker
  sends the will; the new worker births with the next `bdSeq`.
- **Mapping as §6,** with: integers and floats with a scale or offset are sent as
  Double (the scaled value); arrays are one metric per element (`plc/arr/0`);
  `Documentation` is the tag's label (the pool has no description), left out when it
  is just the id. Stale is sent as `Quality` 0 until checked with Ignition.
- **By exception (4).** Checked every tick for each node / device whose
  `minIntervalMs` has passed, against what the host has: the latest value wins, a
  value that changes and returns within the interval is not sent. DATA has alias,
  timestamp and value only (no name, no datatype); `Quality` only when it is not good
  or has changed.
- **Rebirth (5).** NCMD by name or alias 1, at most once per 5 s (a second request
  waits); other commands and unreadable payloads are logged and ignored. A changed tag
  list (names, types, units, labels) gives new births; removed devices get DDEATH
  first.
- **Outage (6).** Buffered DATA carries a session number in front; at send time
  `spb_for_send()` adds `seq` and, if the entry is from before the last birth, marks
  every metric `is_historical`. So the backlog after a reconnect, and DATA queued
  before a rebirth, arrive as history after the births. A changed tag list drops the
  buffer (counted as dropped).
- **Primary host (7).** STATE 3.0 (`spBv1.0/STATE/<id>`, JSON) and 2.2 (`STATE/<id>`,
  `ONLINE` / `OFFLINE`) are both read. Offline: we publish NDEATH ourselves and
  reconnect (a clean disconnect does not fire the will), then wait for online.
- Host suite ALL PASS twice: settings 161, rules 89, queue 22, encoder 23 + 28,
  publisher 65, TLS 14, outage 36, two links 21, Sparkplug 66.

### Step 8: own broker for each, screens, done 2026-12-12

The first version of the page had one broker for both. The user asked for a broker of its
own for Sparkplug B and for two entries in the menu, so steps 1 to 7 were reworked:

- The program runs as two services (§4). `json.enabled` and the `sparkplug` block in
  `mqtt.json` are gone (never released; a file that has them still loads as JSON
  settings). `mqtt_config` has one set of broker checks for both documents.
- `bdSeq` moved to `/etc/plc/sparkplug_bdseq`.
- New `tests/mqtt/host/stack.sh`: the real plc-firmware, init scripts and both services
  on the PC with their real paths, in a sandbox, no root; also good for trying the web
  pages without a Pi. `stack_test.py` (39 checks) drives it over REST with two brokers,
  one with TLS and a login: separate files and certificates, a save restarts only its
  own service, the other keeps its process, connection and waiting messages (JSON
  broker down, Sparkplug saved, broker back: no message missing), same client id on one
  broker refused.
- `spb_test.py` now 72 checks (two brokers at the same time), settings 171.
- New `tests/hmi/`: draws tabs of the real HMI into pictures on the PC.
- Checked in the browser against that stack: each page, one failing, both online, the
  clash message, phone width. HMI IoT and Overview checked as pictures: both connected,
  JSON refused with Sparkplug online.

### Step 9: on the Pi, 2026-12-12 (Ignition open)

- Installed on the Pi (publisher r9, firmware r17, HMI r27, web r10); the JSON settings
  saved by the version before load unchanged.
- `run_mqtt_api_test.py` 66/66 (Sparkplug next to JSON, own port and CA),
  `run_mqtt_test.py` 34/34.
- New `run_both_test.py`, 34 checks: both at once to two brokers, values from the Modbus
  simulator on both sides; JSON broker stopped: Sparkplug stays connected, no JSON
  message lost; Sparkplug broker stopped: JSON stays connected, then births and the
  backlog marked historical; worker killed: NDEATH, next `bdSeq`, JSON untouched; no gap
  in `seq`.
- `--timing`: 6.0 JSON messages a second (all tags plus 256 registers each) and 3.9
  Sparkplug ones, nothing lost. Worst scan start 0.17 ms (probe, all loads) and 0.25 ms
  (real plc-runtime, 2 minutes), 0 missed.
- **Timing gate (§8) passed**, `--gate` 44/44: TLS on both, a rebirth command every 5 s,
  both brokers dropped every 10 s. 33 drops, 33 reconnects each, 64 rebirths; 2852 JSON
  messages, none lost; neither publisher restarted. Worst scan start 0.16 ms (probe, all
  loads) and 0.25 ms (real plc-runtime, 2 minutes), 0 missed. One difference from §8: not
  every tag changed every scan, only those that do so on the device (counters, PLC
  timing, the test program's values).
- Open: Ignition, with the quality code for stale; the HMI seen on the panel.
