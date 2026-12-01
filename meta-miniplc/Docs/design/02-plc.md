# Design 02: PLC (web programming, LD + ST, constant scan time)

| | |
|---|---|
| Status | **APPROVED 2026-11-29**, all eight recommendations in §11 accepted. Steps 0 to 7 built and tested on the Pi B+ the same day; step 8 (24-hour run, image) open. What turned out differently: §12 |
| Builds on | Design 01 (tags), all six steps done, `main` at `d3ccb74` |
| Reference | `studio.rungs.dev` 1.9.0, reviewed hands-on. Ideas only: no code, artwork, examples or texts are copied |
| Not in scope | Programming on the touchscreen |

## 1. Goal

Create, check, test, apply and watch PLC programs in the browser, under
**Configuration > PLC**, using every tag and pool register. The program runs at
a constant cycle time whatever else the device is doing.

Done means:

1. A user writes a program in ladder (`_LD`) or structured text (`_ST`), or
   mixes both in one project, without installing anything.
2. Every tag (DLMS, Modbus, system, I/O) and every pool register can be used.
3. A program with an error cannot be applied. It can be simulated and tested
   first without touching the outputs.
4. At a 10 ms cycle, the scan never starts more than **1 ms** late and no cycle is
   missed in 24 hours of full load (§4.4). Every future protocol must pass the same test.
5. If the program, the runtime or the web server fails, outputs go to a defined
   safe state, and the PLC keeps running when only the web server fails.

## 2. Requirements

| # | Requirement | Source |
|---|---|---|
| R1 | Programming in the browser, Configuration > PLC | user |
| R2 | Languages: ladder (LD) and structured text (ST) | user |
| R3 | Use all tags and all registers of the pool | user |
| R4 | Test: find errors before applying | user |
| R5 | Constant execution time, independent of features and protocols | user |
| R6 | Useful features of the reference site | user |
| R7 | Defined behaviour when an input is stale or bad | design 01 |
| R8 | Defined outputs on stop, fault and crash | PLC practice |
| R9 | Online view: see power flow and values while running | PLC practice |
| R10 | A bad download can be undone (versions, roll back) | PLC practice |
| R11 | Works on other boards (`MACHINE`), not only the B+ | product |

## 3. What exists today

| Finding | Where | Effect |
|---|---|---|
| Web PLC page is a placeholder | `web/src/App.jsx` | Nothing to keep |
| Only bit logic works. MOV, CMP, TON, TOF, CTU are accepted and **ignored** | `ladder_vm.c` | A program can load and do the wrong thing silently |
| Own 4 x 512 register map, not the pool, not tags | `register_map.c` | Cannot use meter or Modbus values |
| Scan thread lives inside the REST server process | `plc_main.c` | A web server crash stops control |
| Normal priority, no memory locking | `plc_main.c` | Any busy process delays it |
| Sleeps "period minus work", so errors add up | `plc_engine.c` | Cycle is always too long (§4.1) |
| No input or output image: each bit is read and written live, under a lock shared with REST threads | `register_map.c`, `/api/io/do` | A value can change in mid-scan, and the scan can wait for a web request |
| Nothing sets outputs on stop, fault or crash | `gpio_gpiod.c` | Outputs keep their last state |
| Program loads into the live buffer during a scan | `ladder_vm_load_blob()` | A scan can run half a program |

Conclusion: **replace the engine**, do not extend it. GPIO wiring and
`/etc/plc/config.json` stay.

## 4. Constant execution time

### 4.1 Measured on the Pi B+ (kernel 5.15.92, product running)

A test program with a 10 ms cycle and 0.5 ms of work. "Late" is the worst
delay of a cycle start. Runs were 20 to 60 s, so true worst cases are higher.
"Today" copies the firmware's loop; it is not the firmware itself.

| Load | Today: late | Today: average cycle | Priority + absolute time: late | Average cycle |
|---|---|---|---|---|
| Normal, product running | 2.7 ms | 10.15 ms | **0.6 ms** | 10.00 ms |
| CPU hog | 2.7 ms | 10.24 ms | **0.3 ms** | 10.00 ms |
| SD card writes | 3.4 ms | 10.27 ms | **0.4 ms** | 10.00 ms |
| Web pages, 4 clients flat out | 15.9 ms | 11.67 ms | 7.5 ms | 9.99 ms |
| All together | **21.1 ms** | 11.40 ms | **11.3 ms**, 1 missed cycle | 10.00 ms |

With priority and absolute time, by kind of network traffic:

| Traffic | Late |
|---|---|
| 3 browsers polling tags and registers every second | 0.8 ms |
| REST flat out, 4 clients | 1.8 ms |
| One page load every 2 s | **6.1 ms** |

**Conclusion 1.** Real-time priority alone fixes CPU and SD load.

**Conclusion 2.** It does not fix network load. Kernel tracing shows why: the Pi's
Ethernet is on USB, and the kernel handles packets in "softirq" code (up to
4 ms per run) which this kernel does not let any program interrupt, whatever
its priority. One page load breaks the target. **A real-time kernel is needed.**

### 4.2 The architecture that keeps it constant

```
 NORMAL PRIORITY (may be slow, may crash)          REAL-TIME PRIORITY
 nginx  plc-firmware  miniplc-hmi                 +--------------------------+
 dlms-poller  modbus-poller  (MQTT, ...)          |  plc-runtime             |
        |            |                            |                          |
        v            v                            |  scan thread  FIFO 80    |
   +-------------------------+   exchange thread  |   1 read GPIO            |
   | register pool + tags    |<==================>|   2 take input image     |
   | (shared memory)         |   FIFO 10, 20 ms   |   3 run program (VM)     |
   +-------------------------+                    |   4 write GPIO           |
                                                  |   5 hand over out image  |
                                                  +--------------------------+
```

| Rule | Why |
|---|---|
| **Own process** `plc-runtime`, plain C, few dependencies | Web, HMI and drivers can crash or restart without touching it |
| Scan thread `SCHED_FIFO` 80, all memory locked, allocated before start | Nothing normal can delay it; no page faults |
| `clock_nanosleep` to **absolute** times | No drift |
| **The scan thread never touches the pool.** A second thread copies tags in and out through lock-free buffers that swap | The pool lock can wait 100 ms. The scan must never wait for a driver |
| No files, no network, no logging, no `malloc` in the scan | Each can block |
| Timers use the time taken at scan start | The same inputs give the same result |
| Loops have an instruction budget (§5.4) | A program cannot run forever |
| A new program is prepared completely, then swapped between two scans | No stop, no half program |
| **Drivers never get real-time priority** | Adding a protocol cannot change the scan |

The exchange costs up to 20 ms extra delay for meter and Modbus values, which
change every second or slower. Local GPIO has no such delay.

### 4.3 Real-time kernel

- PREEMPT_RT patch for 5.15, added with a `.bbappend` and config fragment in
  `meta-miniplc`. `meta-raspberrypi` stays untouched.
- The USB driver's fast interrupt (FIQ) stays on, with a patch of ours that makes
  it safe on this kernel. The usual advice, to switch it off, does not work on the
  B+: see §12.
- The cost is lower network speed and some CPU. We measure both.
- Also: gzip and long cache time for the web files, so a page load is
  small and happens once per version.

**This is the biggest risk, so it is step 0, before any PLC code.** If the B+ cannot
reach 1 ms, the choices are (a) a longer cycle or looser target on the B+,
stated honestly, or (b) a Pi 4: four cores, one reserved for the PLC, and
Ethernet that is not on USB. The design is the same on either board.

### 4.4 The gate for every future feature

`tests/plc/run_jitter_test.py` runs a fixed program on the Pi while it applies
CPU load, SD writes, web and REST load, a dead meter, a dead Modbus device and HMI use.

| Check | Limit |
|---|---|
| Start of scan late | max 1 ms (goal 0.5 ms) |
| Missed cycles | 0 |
| Average cycle | 10 ms +/- 0.1 % |
| Scan time of the fixed program | max within 0.5 ms of its median |
| Duration | 10 minutes per change, 24 hours before a release |

### 4.5 Budget on the B+

Measured with a prototype interpreter: about **115 ns per instruction** (mixed,
poor cache use), 97 ns for a 64-bit multiply. One tag read is 3.9 us.

| Item | Value |
|---|---|
| Cycle time | 10 ms default, 5 to 1000 ms |
| Largest project | 10,000 instructions, about 1.2 ms |
| Scan time allowed | 50 % of the cycle, checked before applying |
| Watchdog | 3 cycles, then FAULT |
| Exchange of 100 tags | about 0.4 ms every 20 ms, 2 % CPU |

## 5. Programs and languages

### 5.1 Project

- A project has up to 16 **programs**, each in one language. The name carries it:
  `Motor_LD`, `Tank_ST`. The suffix is added automatically.
- Programs run top to bottom in a fixed order, every cycle or every Nth cycle.
- **Function blocks**: the user's own reusable blocks in LD or ST with
  inputs, outputs, in-outs and locals. Step 7.
- Stored as one JSON document, so it can be exported, imported, compared and kept in git.

### 5.2 Variables

| Kind | Example | Read | Write |
|---|---|---|---|
| Digital input | `io.di1` to `io.di4` | yes | no |
| Digital output | `io.do1` to `io.do4` | yes | yes |
| Tag of a driver | `meter1.p_imp`, `modbus1.temp` | yes, scaled | no: it has one writer, its driver |
| PLC tag (new) | `plc.pump_on` | yes | yes. Seen by web, HMI, later MQTT |
| Pool register | `%R6000:UINT`, `%R6010:REAL` | all 50,000 | only R registers no other tag uses |
| Local | `step`, `t1` | yes | yes, private to its program |
| Constant | `LIMIT : REAL := 80.0` | yes | no |

- Types: BOOL, INT, UINT, DINT, UDINT, LINT, REAL, LREAL, TIME, arrays of these, and the
  standard function block types. STRING is later.
- Tags are chosen from a searchable list, or typed with auto-complete.
- Digital I/O becomes tags in the reserved I registers (5000 to 5999).
- **RETAIN** variables survive a power cut (step 7). Saved at most once a minute, to
  protect the SD card, so up to a minute of change can be lost.
- Writing to a Modbus device needs driver work and is a later phase.

### 5.3 Stale or bad inputs (R7)

Every tag used as an input has a quality bit, `meter1.p_imp.OK`, and a policy:

| Policy | Value used when not good |
|---|---|
| **Hold** (default) | Last good value; 0 if there never was one |
| Substitute | A fixed value the user enters |

The checker **warns** when a tag drives a physical output and its `.OK` is never
used. The program keeps running: one broken meter must not stop the machine.

### 5.4 One compiler, one machine

```
 ladder (JSON rungs) --\
                        >-- checker --> bytecode --> VM in plc-runtime
 structured text  -----/                        \--> same VM in the simulator
```

- LD and ST compile to the **same bytecode**, so they mix, and behave the same.
- The compiler is a small C program on the device, `plc-compiler`, started by
  `plc-firmware` at low priority with time and memory limits. A hostile or broken
  program text cannot reach the runtime.
- The simulator and tests use the **same VM**, so a tested program behaves the same when
  applied. A second one in JavaScript would drift.
- `plc-runtime` verifies bytecode again when loading (checksum, operands, jumps).
- Written in-house. Existing compilers were considered: MATIEC is GPL-3.0 and
  produces C, which needs a C compiler on the device. Ours has no such dependency.

### 5.5 Instructions

IEC 61131-3 names, vendor-neutral, and the same in LD and ST.

| Group | First version | Later |
|---|---|---|
| Bit | NO/NC contact, coil, negated coil, set, reset, R_TRIG, F_TRIG, SR, RS | |
| Timer / counter | TON, TOF, TP, TONR (retentive), CTU, CTD, CTUD | |
| Compare | EQ NE LT GT LE GE, LIMIT, in-range | |
| Math | ADD SUB MUL DIV MOD ABS NEG SQRT MIN MAX, SCALE | trigonometry, EXPT |
| Move / logic | MOVE, SEL, AND OR XOR NOT, SHL SHR, conversions | bit fields |
| Control | rung disable, no-op, comment | |
| Array | index with bounds check | copy, fill, average, sort, FIFO |
| Process | | PID, ramp, hysteresis, average |
| String | | all |

ST: `:=`, IF/ELSIF/ELSE, CASE, FOR, WHILE, REPEAT, EXIT, RETURN, expressions,
block calls, comments.

| Run-time error | Result |
|---|---|
| Divide by zero, value not a number | Result 0, flag `plc.math_error`, logged, program continues |
| Array index out of range, loop budget used up, watchdog | **FAULT**: outputs safe, program line shown |

### 5.6 Operating states and outputs (R8)

| State | Program | Outputs |
|---|---|---|
| STOP | no | safe state |
| RUN | yes | driven |
| FAULT | no, until the user resets | safe state |

- Safe state per output: **off** (default) or hold.
- After power-up the device returns to RUN only if it was in RUN.
- A supervisor process holds the GPIO lines too. If `plc-runtime` crashes, it sets the
  safe state, restarts it, and gives up after 3 crashes in a minute.
- The hardware watchdog (`/dev/watchdog`) can reset a hung device. Optional, off for now.

These are ordinary control functions, **not functional safety**. Emergency
stops stay hard-wired.

## 6. Test before apply (R4)

| Level | What it does | Blocks apply |
|---|---|---|
| **1. Check** | Runs while typing. Syntax, types, unknown tags, writing a read-only tag, same coil driven twice, missing parts of a rung, unused variables, instruction count and estimated scan time | errors yes, warnings no |
| **2. Simulate** | Start, pause, single step. Inputs from switches and fields, or live values. Runs in a separate process on the device: **real outputs are never touched** | no |
| **3. Test cases** | Saved scenarios: set inputs, advance scans or time, expect outputs. Time is simulated, so a 1-hour timer tests in milliseconds | failures yes, unless the user confirms |
| **4. Apply** | Shows what changes, asks for confirmation, swaps between scans. Keeps the last 5 versions, with roll back | |

Variables with the same name and type keep their value across an apply.

## 7. Web page

| Tab | Content |
|---|---|
| **Logic** | Ladder or text editor, instruction bar by group, check results below |
| **Variables** | Table: name, type, kind, start value, policy, description |
| **Tests** | Test cases, run one or all |
| **Trend** | Chosen variables over time, simulated or live |
| **Runtime** | State, run / stop, scan time, lateness histogram, missed cycles, versions, roll back |

Left: programs and blocks. Right: I/O panel with live values and switches.
Bottom: errors, warnings, info, tests; clicking one jumps to its place.

- **Online view:** live power flow in ladder and values beside variables,
  about 5 times a second. Reading it never touches the scan thread.
- Undo, redo, copy, paste, drag and drop, keyboard use, light and dark.
- Two people editing: the second save is refused, not silently overwritten.

### 7.1 Features of the reference site

| Feature | Us | Note |
|---|---|---|
| `_LD` and `_ST` programs | **yes** | |
| Ladder editor: instruction groups, rungs, branches, branch levels, comments | **yes** | drawn by our own code |
| ST editor with colours and line numbers | **yes** | |
| Tags table: name, type, usage, array size, default | **yes** | plus live device tags and quality |
| Start, pause, stop, step, scan counter | **yes** | same VM as the device |
| I/O panel with switches | **yes** | |
| Live power flow | **yes** | in simulation **and** on the real device |
| Trend | **yes** | |
| Test cases (set inputs, advance, expect) | **yes** | form as well as text |
| Error / warning / info / test panel | **yes** | |
| Undo, redo, dark mode, open and save file | **yes** | |
| Example library | **yes** | our own examples, for our I/O and tags |
| Add-On Instructions | **yes, step 7** | as IEC function blocks |
| Print | later | |
| Array and string instructions | later | |
| Rockwell names (XIC, OTE), L5X import / export | no | IEC names instead |
| AI assistant, sign-in, share links, courses | no | need the cloud; our device works offline |
| *Not there, we add:* apply to hardware, versions, quality, timing check, retain | **yes** | |

## 8. Parts and interfaces

| Part | Change |
|---|---|
| `plc-runtime` (new recipe) | Supervisor, scan thread, exchange thread, VM, GPIO |
| `plc-compiler` (new, same source tree) | Checker, compiler, simulator, test runner |
| `plc-firmware` | REST below. **Removed:** scan thread, `ladder_vm`, `register_map`, `/api/registers`, `/api/io/do`, `/api/project/*`, `/api/program/*`, in-process plugins. `/api/io` is kept, from tags |
| Tag registry | New sources `plc` and `io`; refuses a Modbus or DLMS address the PLC writes |
| `libmdcu-pool` | None expected to the layout. Used only by the exchange thread |
| Kernel | Real-time patch, two small patches of ours, config fragment |
| nginx | gzip, cache headers |
| HMI | PLC tab and Overview show `plc.*` and `io.*` tags (2026-11-30); run, stop and reset from the PLC tab (2026-12-01) |

| REST | Purpose |
|---|---|
| `GET/POST /api/plc/project` | Draft, with a revision number |
| `POST /api/plc/check` | Errors and warnings with positions, size, estimated time |
| `POST /api/plc/test` | Run test cases |
| `POST /api/plc/sim` | Start, step, set inputs, values, stop |
| `POST /api/plc/apply`, `/rollback` | Check again, then swap |
| `GET /api/plc/versions` | Last 5 |
| `POST /api/plc/run`, `/stop`, `/reset` | State |
| `GET /api/plc/status`, `POST /api/plc/online` | Timing, state, live values |

Files: `/etc/plc/plc/` (draft, applied program, versions), written atomically.
New status tags: `plc.state`, `plc.scan_us`, `plc.scan_max_us`,
`plc.late_max_us`, `plc.missed`, `plc.math_error`.

## 9. Steps

Each ends with tests on the Pi and stops for approval, as in design 01.

| Step | Content | Done when |
|---|---|---|
| **0** | Real-time kernel on the B+ | Jitter test within §4.4, network and HMI still fine. **Go / no-go** |
| **1** | `plc-runtime`: timing, GPIO, states, safe outputs, supervisor, status tags; old scan removed | Jitter test passes; killing any process gives safe outputs |
| **2** | VM and compiler, ST first | Language tests on PC and Pi |
| **3** | LD compiler, tag and register binding, quality policies, REST, apply, roll back | A REST-loaded program switches an output from a Modbus value |
| **4** | Web: project, variables, ST editor, check, runtime tab | Usable end to end in ST |
| **5** | Web: ladder editor and online view | Usable end to end in LD |
| **6** | Simulation, test cases, trend | §6 complete |
| **7** | Function blocks, RETAIN, examples, import / export | §7.1 complete |
| **8** | 24-hour run, documentation, full image | §1 all met |

## 10. Risks

| Risk | Answer |
|---|---|
| Real-time kernel unstable or too slow on the B+ | Step 0 decides first; Pi 4 alternative |
| RT patch does not match this kernel exactly | Known at step 0; a small rebase, or another 5.15 |
| Ladder editor is the largest piece of web work | After the compiler, so it is tested without a UI |
| **No login on the web interface**: anyone on the network can change the program | Acceptable for a POC only. Must be solved before commercial use |
| SD card wear | Only saves and RETAIN write, both limited |

## 11. Decisions (all approved as recommended)

| # | Question | Recommended |
|---|---|---|
| 1 | Replace the old ladder engine and its REST endpoints (§3, §8)? | **Yes**. Nothing in the web page or HMI uses them |
| 2 | Real-time kernel first, as go / no-go? | **Yes** |
| 3 | Target: 10 ms cycle, start never more than 1 ms late | **Yes** |
| 4 | IEC names (TON, coil), not Rockwell names (XIC, OTE) | **IEC** |
| 5 | Bad input: hold the last value, with an `.OK` bit and a warning | **Hold** |
| 6 | Outputs on stop, fault and crash | **Off**, hold selectable per output |
| 7 | Failed test cases block apply, with a confirmed override | **Yes** |
| 8 | Downloads: kernel RT patch (kernel.org, for step 0) and CodeMirror 6 (npm, MIT, ST editor, for step 4) | **Yes to both**; sizes stated before each download |

## 12. Results and what turned out differently

### Step 0: real-time kernel, GO

Same test (`tests/plc/run_jitter_test.py`), same Pi B+, product running:

| Load | Stock kernel: start late, at most | Real-time kernel |
|---|---|---|
| CPU | 0.20 ms | 0.16 ms |
| SD card writes | 0.35 ms | 0.18 ms |
| Web pages flat out | 6.6 ms | **0.17 ms** |
| REST flat out | 1.7 ms | **0.16 ms** |
| Ping flood | 0.66 ms | 0.14 ms |
| All together | **14.5 ms, 29 cycles missed** | **0.17 ms, none missed** |
| All together, 10 minutes (60,000 cycles) | | **0.17 ms, none missed** |

The real `plc-runtime` with a 2,684-instruction program, all loads, 3 minutes: 18,587
cycles, at most 0.24 ms late, none missed, scan 0.39 ms on average and 0.58 ms at most.
Idle CPU with the product running: 79 %. Download speed 2.9 MB/s.

Patches needed (in `recipes-kernel/linux/`):

1. **`patch-5.15.92-rt57`** from kernel.org. Applies without conflicts.
2. **USB fast interrupt.** With it off, as usually advised, the B+ takes about 10,000
   USB interrupts a second, each in three threads, and has no CPU time left. With it
   on, the USB driver had no locks at all on a single-core real-time kernel (it tests
   `CONFIG_PREEMPT`), and sections that block the fast interrupt could be preempted. Fixed.
3. **Display.** `dma_sync_wait()` spins; from the display driver's interrupt thread
   that kept the DMA thread from ever reporting completion. At HMI start the CPU was
   blocked for about 3 s. It sleeps between checks now.

Seen under full load for 10 minutes: two short touch-panel read errors (it retries at
the next poll). Not compared with the stock kernel yet.

### The rest

- **Scheduler throttling** is switched off by `plc-runtime` (`sched_rt_runtime_us` = -1). It
  would stop the scan for 50 ms whenever all real-time work together, interrupt
  threads included, takes 95 % of a second.
- **Empty ladder branches** are errors: they would always pass power.
- Own blocks are copied in at every call, so there is no call stack and nested or
  recursive calls cannot change the scan time unexpectedly.
- Logic has no short-circuit: both sides of AND and OR are always worked out.
- The online view copies at most 1,024 values per cycle. A program with more values
  shows a view put together over several cycles.
- Retained values are saved once a minute and on a clean stop. A crash of the runtime
  falls back to the last saved values.
- The **`.OK` warning** is per project, not per output: it appears when outputs are driven
  and a tag's quality is never used anywhere.
- Not built: print, forcing values, array and string instructions, process blocks.
