# Design 01: Tag model (on-device Unified Namespace)

| | |
|---|---|
| Status | **APPROVED 2026-11-29**, all defaults in §12 accepted |
| Date | 2026-11-29 |
| Settles | `requirement.docx` §8, open decision 1 (tag model) and 2 (isolation model) |
| Does not settle | Open decision 3 (how device roles are presented) |

## 1. Goal

Give every value in the device one **name**, one **type**, one **unit**, and an
honest answer to "can I trust this value right now?". Drivers write tags.
Logic, HMI, web and (later) MQTT read tags, without knowing which protocol they
came from.

Done means:

1. Every configured DLMS and Modbus reading appears as a tag, with no extra setup.
2. A value that stops updating is never shown as good, whatever the cause:
   meter off, one reading failing, driver killed, or driver hung.
3. The web Tags page and the HMI show tags from any driver with no per-protocol code.
4. A crashed driver cannot corrupt or block any other process.

Not in this phase: writing to devices, ladder on tags, MQTT, history, alarms,
more than one meter or Modbus device, retained values.

## 2. Decisions already agreed (2026-11-29)

| # | Decision |
|---|---|
| A | Values stay in the existing register pool. A tag table adds metadata, quality and time. |
| B | Tags are created automatically from DLMS and Modbus readings; editing is optional. |
| C | Multi-word values are stored low word first (the pool's native order). |
| D | One process per driver. Modbus moves out of the HMI. |

## 3. What the code does today

Checked against the source at `aa5c38d`.

| Finding | Where | Effect |
|---|---|---|
| **Pool lock is not safe with more than one writer process** | `mdcu_pool.c` | Wrong values and device-wide hangs, see §4 |
| Modbus stores high word first, DLMS low word first | `modbus.c`, `dlms_master.c` | Same data type, two layouts |
| HMI Modbus tile reads only the first pool word | `menu.c:1189` | Wrong for any 32/64-bit value |
| Modbus runs on the HMI's UI thread, 2 s timeout | `menu.c:1697`, `modbus.c` | A dead device freezes the screen on each attempt |
| Modbus `pollMs` is stored but never used; the rate is fixed at 1 s | `menu.c:62`, `1694` | The setting has no effect |
| Any Modbus error, even one bad address, drops the link and skips the remaining readings | `mb_poll_all()` | One wrong entry stops everything after it |
| DLMS values too big for their type wrap silently | `store_value()` | Wrong number shown as good |
| Reading names may be empty or repeated | REST validation | Names cannot be used as identifiers yet |
| Overlapping pool addresses give a warning in the web page only | `Modbus.jsx`, `Dlms.jsx` | Two readings can overwrite each other |
| System tags (`sys.cpu_temp`, ...) are a fixed list in C | `rest_api.c`, `k_tags` | First seed of this model; gets absorbed |
| In-process `.so` plugin loader, no plugins | `plugin_manager.c` | Superseded by decision D; left alone for now |

## 4. First step: make the pool lock safe

Decision D means more writer processes, so this comes before any tag work.

The pool has one global sequence counter. A writer adds 1 before and 1 after;
an odd number means "busy". That works for one writer only:

- **Two writers at once** make the number even again while both are still
  writing, so readers accept half-written values.
- **A writer killed between the two steps** leaves it odd forever. Every reader
  of a 32/64-bit value or block, in every process, then spins at 100 % CPU.
  Restarting the driver does not help. The pool has to be recreated (a reboot).

A stress test was run with the real `mdcu_pool.c` on a private memory segment,
on this PC and on the Pi B+ (kernel 5.15.92):

| On the Pi | Torn reads, two writers | Writer killed mid-write |
|---|---|---|
| Today | 84,943 of 2.7 million | Unrelated reader **hangs after the first kill** |
| Prototype of the fix | 0 of 3.7 million | No hang in 100 kills |

The test writes continuously, so it is far harsher than normal use, where this is
rare; it has not been seen in the product. `dlms-poller` stops cleanly, but the
HMI has no stop handler: saving Modbus settings ends it wherever it is, possibly
mid-write. So does any crash or forced kill.

**Fix:**

- Writers take a shared, *robust*, priority-inheriting mutex stored in the pool,
  then use the sequence counter as now. If an owner dies, the kernel hands the
  lock to the next process, which repairs the counter.
- Readers stay lock-free. After 64 failed tries a reader takes the mutex once
  instead of spinning.
- Waiting for the mutex is limited to 100 ms, in case a writer is frozen (not
  dead) while holding it. Writes and block reads then return an error.
- Pool creation is serialised with a file lock. Today two processes starting
  together can both initialise it.
- The segment name carries the layout number (`/mdcu_pool.v2`, then `.v3` and
  `.v4` with the tag table), so an old binary can never map or wipe the new layout. The C functions keep their names and signatures.

## 5. Tag model

### 5.1 What a tag is

| Field | Example | Notes |
|---|---|---|
| `id` | `meter1.e_imp` | Unique, stable. `<device>.<name>`, max 63 characters |
| `label` | `E_IMP` | Free text for display |
| `type` | `u32` | bool, u16, i16, u32, i32, u64, i64, f32, f64, string |
| `count` | `1` | Above 1 means an array, `modbus1.temps[3]` |
| `address` | `6100` | Pool register of the raw value |
| `scale`, `offset` | `0.001`, `0` | value = raw x scale + offset |
| `unit` | `kWh` | |
| `access` | `r` | `rw` is reserved for a later phase |
| `staleMs` | `10000` | Maximum age before the value is stale |
| `source` | `dlms` | Which driver writes it: `dlms`, `modbus`, `sys` |
| `origin` | | Hash of what it is read from (meter address + OBIS code). If that changes, the tag starts again as `waiting`, and a driver still on the old settings cannot write it |
| `description` | | Optional; kept by `plc-firmware`, not in shared memory |

Each tag has exactly **one writer**. The pool keeps the **raw** value. Scaling
is applied when reading, so no precision is lost.

### 5.2 Names

- DLMS and Modbus connections get an optional **device name**, default `meter1`
  and `modbus1`.
- The name part is the reading's name in lower case, with anything other than
  `a-z 0-9` turned into `_` (runs become one, none at the ends).
  `Voltage L1 (V)` becomes `meter1.voltage_l1_v`.
- An unnamed reading uses its address: `meter1.1_0_1_8_0_255` (`_a5` added for attribute 5), `modbus1.holding_100`,
  `modbus1.u9_holding_100` for unit 9, `modbus1.holding_5_b3` for bit 3.
- Renaming a reading renames its tag. Reordering readings does not.

### 5.3 Quality

| Quality | Code | When |
|---|---|---|
| `good` | 192 | Last read worked and is recent |
| `stale` | 500 | Was good, but older than `staleMs` |
| `bad` | 0 | Last read failed; the previous value is kept for reference |
| `waiting` | 0 | Not read yet since start |

The codes follow Sparkplug B (192 good, 0 bad, 500 stale); to be rechecked
against the specification in the MQTT phase. A bad tag also has a reason:
`no-connection`, `rejected` (device refused), `bad-type`, `out-of-range`, `interrupted` (the driver died while
storing the value; the half-written number is then not offered as a last good value).

Two rules matter most:

- **Staleness is worked out by the reader, from the age of the value.** A dead
  or hung driver cannot mark its own tags, so nothing depends on it doing so.
- **Out-of-range values become `bad / out-of-range`.** They no longer wrap.

Default `staleMs`: the larger of 3 x `pollMs` and 10 s.

### 5.4 Time

Only the **monotonic** time of the last good read is stored. The wall-clock time
shown to users is calculated when read. The Pi has no battery clock, so a stored
wall-clock time from before the first NTP sync would be wrong forever; this way
it corrects itself. A meter's own clock is not used in this phase.

## 6. Where it lives

```
 /etc/plc/dlms_master.json ─┐
 /etc/plc/modbus_master.json┼─> plc-firmware ──builds──> tag table (shared memory)
 /etc/plc/tags.json ────────┘   (only writer of           │ descriptors + status
   optional edits                the descriptors)         │
                                                          │
 dlms-poller ───── value + quality + time ───────────────>│
 modbus-poller ─── value + quality + time ───────────────>│ /dev/shm/mdcu_pool.v4
 miniplc-hmi ───── sys.* tags ───────────────────────────>│ (pool + tag table)
                                                          │
                  HMI, REST/web, later ladder and MQTT <──┘
```

- **Descriptors** (§5.1) are 512 fixed slots in shared memory, written only by
  `plc-firmware` and rebuilt at start and on every save. A generation number
  tells readers to reload. This refines decision A slightly: no process has to
  parse another driver's JSON.
- **Status** per slot: fingerprint (id, type, size, address, origin), quality, reason,
  last good time, error count.
- Pool and tag table share one segment and one lock, so a value, its quality and
  its time are always read as **one consistent snapshot**.
- The fingerprint is checked on every read and write. If the table was rebuilt in between,
  the write is refused and the driver looks its slots up again, so a late write
  can never land on another tag.
- Settings files changed by hand are picked up within about 2 seconds. A damaged
  file costs only its own tags.
- The DLMS and Modbus settings are now also saved by temporary file and rename.
- A rebuild keeps the status of unchanged tags.
- If `plc-firmware` is down, drivers keep polling and existing tags keep working.
- `/etc/plc/tags.json` stores only user edits (label, unit, scale, offset,
  staleMs, description), keyed by tag id. It is written to a temporary file and
  renamed, so a power cut cannot leave half a file.

Capacity: 32 DLMS + 64 Modbus + system tags is about 100 of 512 slots. A Modbus
reading with a quantity is **one array tag** (it is read in one transaction, so
it shares one quality), not up to 2000 separate tags.

### C interface (in `libmdcu-pool`, no JSON, no new dependency)

```c
int  mdcu_tag_find (const char *id, mdcu_tag_ref_t *ref);
int  mdcu_tag_at   (uint32_t index, mdcu_tag_ref_t *ref);      /* list all */
int  mdcu_tag_desc (const mdcu_tag_ref_t *ref, mdcu_tag_desc_t *out);
int  mdcu_tag_read (const mdcu_tag_ref_t *ref, uint16_t index, mdcu_tag_val_t *out);
                        /* raw, scaled value, quality, reason, age */
int  mdcu_tag_write(const mdcu_tag_ref_t *ref, const uint16_t *words, uint32_t n);
int  mdcu_tag_fail (const mdcu_tag_ref_t *ref, mdcu_reason_t reason);
uint32_t mdcu_tag_generation(void);
int  mdcu_tags_publish(const mdcu_tag_desc_t *tags, uint32_t n, uint32_t *bad);
                        /* plc-firmware only */
```

Measured on the Pi B+: read 6 us, find 94 us at worst (512 tags), publishing 512
tags 19 ms.

`libmdcu-pool` is MIT and stays free of Gurux, so the GPL boundary does not move.

## 7. Driver rules (open decision 2)

Every driver, `dlms-poller`, `modbus-poller`, and your own DLMS code later, follows the same contract:

1. Own process, own init script, own `/etc/plc/<driver>.json`.
2. Supervisor plus worker with restart backoff (as `dlms-poller` has).
3. Writes only its own tags, with `mdcu_tag_write` or `mdcu_tag_fail` per reading.
   Finds them with `mdcu_tag_match` (source, origin, address, type), again whenever
   the generation changes. Once a tag table exists, a reading without a tag is not
   stored: its address may belong to another tag.
4. Publishes a liveness stamp and link status.
5. One failing reading must not stop the others; only a transport error drops the link.
6. Never links another driver's libraries.

Replacing Gurux with your own client then changes one process and nothing else.

## 8. REST and screens

| Call | Purpose |
|---|---|
| `GET /api/tags` | All descriptors + generation |
| `GET /api/tags/values?prefix=meter1.` | id, raw, value, quality, reason, time |
| `GET /api/config/tags` | User edits |
| `POST /api/config/tags` | Merge user edits; `null` resets a field or a tag |

64-bit raw values are sent as text, because JavaScript loses digits above 2^53.
`/api/regs` and `/api/regmap` stay for diagnostics.

- **Web:** new **Tags** page (search, live value, unit, quality badge, age, edit).
  Status shows values from tags, which removes its two decoders.
- **HMI:** DLMS and Modbus tiles read tags. A stale or bad value is shown dimmed
  with its state, never as a plain number.

## 9. What changes for existing setups

| Change | Effect |
|---|---|
| Modbus multi-word values become low word first | Pool values are volatile, so nothing to migrate. The `wordOrder` setting describes the *device* and is unchanged |
| Modbus strings become low byte first | Matches the meter id already in the pool |
| Modbus save restarts `modbus-poller`, not the HMI | Screen no longer restarts |
| `pollMs` starts working for Modbus | Existing configs may poll at a different rate than before |
| Existing config files | Still load. Repeated names get `_2`, `_3` until the next save |
| Library, firmware, HMI and pollers | Must be updated together, then rebooted |

## 10. Build order

Each step is tested and can be committed alone.

| Step | Work | Proof |
|---|---|---|
| 1 | Pool lock fix (**done 2026-11-29**) | Stress and kill test on PC and Pi; all current tests still pass |
| 2 | Tag table in `libmdcu-pool` (**done 2026-11-29**) | Host unit test: snapshot consistency, stale, refused late writes, rebuild |
| 3 | Registry + REST in `plc-firmware` (**done 2026-11-29**) | REST test on the Pi |
| 4 | `dlms-poller` writes tags, HMI writes `sys.*` (**done 2026-11-29**) | Existing DLMS tests + one failing reading, hang and kill give bad/stale |
| 5 | `modbus-poller`, word order, removal from HMI (**done 2026-11-29**) | New Modbus test replacing the stale Phase 1 one; HMI stays responsive with a dead device |
| 6 | Web Tags page, Status and HMI on tags (**done 2026-11-29**, HMI not yet seen on the screen) | Checked live on the Pi with the simulators |

## 11. Later phases: what this must not block

Reference looked at: `studio.rungs.dev`, a browser PLC simulator (TankLevel_LD
and ScaledSearch_LD examples). It is a simulator in the browser; the ideas are
useful, its look and code are not something to copy.

| Seen there | Consequence for us | Phase |
|---|---|---|
| Logic refers to tags by name (`Level`, `HighAlarm`) | The tag id is the operand | Ladder |
| A Tags tab where the user adds memory tags with type, default and description | New `source: logic` tags; `type`, `count`, `description` already fit, default value gets added | Ladder |
| Arrays such as `DINT[8]` | Covered by `count` | now |
| GT, LE, ADD, SUB, MOVE, timers, counters | Our VM accepts MOV, CMP, TON, TOF and CTU but **ignores them**; only bit logic works | Ladder |
| Live power flow and values on the rungs, start/pause/step, I/O panel with toggles | Needs fast tag reads by prefix, and a *force* function with safety rules | Web editor |
| Test cases and trends beside the logic | Simulation mode and short history | Web editor |
| Ladder and Structured Text | Choose one first (suggest ladder) | Web editor |

One rule the ladder phase must decide: what logic does when an input tag is bad
or stale. A simulator never meets this; a real controller does.

Sparkplug B: device name becomes the Sparkplug device, the rest of the id the
metric name, and type, unit and quality map directly.

## 12. Questions, answered 2026-11-29

All approved as proposed.

| # | Question | Decision |
|---|---|---|
| Q1 | Overlapping pool addresses are only a warning today, on purpose. Keep? | Warn inside one protocol; **reject between protocols** (two writers) |
| Q2 | Reject repeated reading names on save? | Yes, inside one device |
| Q3 | Default device names `meter1` and `modbus1`? | Yes, editable |
| Q4 | An out-of-range DLMS value becomes `bad` and keeps the last good number? | Yes |
| Q5 | Show the last value of a bad or stale tag (dimmed), or hide it? | Show dimmed with its state |
