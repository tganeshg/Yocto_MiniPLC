# Design 05: Screens (user pages on the display)

| | |
|---|---|
| Status | **APPROVED 2026-12-18.** Decided by the user: name *Screens*; drag and drop on a canvas in the web page; all object types below; the display may write **PLC variables only**, within limits, after a Yes/No question; all recommendations in §12 accepted |
| Builds on | Display layout (`007f689`: side menu with an empty Screens page), design 01 (tags), design 02 (PLC runtime, timing gate) |
| Mock views | Shown in the chat 2026-12-18: web editor (toolbox, canvas, page list, object settings) and the display (page, page bar, page list) |
| Not in scope | Alarms and alarm lists, recipes, user logins and rights, writing to Modbus or DLMS devices, writing from the web page or MQTT, animations, scripts |

## 1. Goal

A customer builds their own operator pages for the touchscreen in the web page, without
any programming: drag objects onto a page, tie each one to a tag, save. The display shows
them under **Screens** next to the built-in pages.

Done means:

1. Web page **Screens**: add, name, order and delete pages (up to 128). Drag an object
   from the toolbox onto the canvas, move and size it, pick its tag and settings. **Save to
   device** checks everything and stores it; nothing changes on the device before that.
2. Display **Screens**: shows the first page; ‹ › move between pages, the list button
   jumps to any page. Values update by themselves, each with its quality (good, stale,
   bad), like every other page.
3. Buttons and number inputs change **PLC variables** (`plc.*`) only, within the limits
   set on the web page, after a Yes/No question on the display.
4. A save on the web page shows on the display within 2 seconds, without restarting it.
5. Nothing of this delays the PLC scan (design 02 §4.4).

## 2. Requirements

| # | Requirement | Source |
|---|---|---|
| R1 | Up to 128 pages | user 2026-12-17 |
| R2 | Pages designed only in the web page, by drag and drop on a canvas | user 2026-12-18 |
| R3 | Objects: Text, Number, Text value, Lamp, Bar, Gauge, Trend, Picture, Button, Number input | user 2026-12-18 |
| R4 | Writes: PLC variables only, min/max limits, Yes/No question before each change | user 2026-12-18 |
| R5 | Every value with its quality; never a value that looks good when it is not | design 01 |
| R6 | One writer per tag stays true: the display asks the PLC runtime, it never writes the pool | design 01, 02 |
| R7 | No new download for the device build | project rule |
| R8 | The scan never waits for the display | design 02 §4.2 |

## 3. What exists today

| Finding | Where | Effect |
|---|---|---|
| Screens entry in the side menu, page empty ("No screens set up") | `menu.c` `screens_create` | The viewer goes there |
| Page area 716 x 440; a page bar takes 40 | `menu.c` (`PAGE_W`, `PAGE_H`) | **Canvas 716 x 400** |
| Tags by name with value, unit, quality, age | `mdcu_tag.h` (`mdcu_tag_find`, `mdcu_tag_read`) | Objects read tags exactly like the Protocols page |
| `plc.*` tags have one writer, `plc-runtime` (exchange thread, every 20 ms) | design 02 §4.2, §5.2 | Writes go to the runtime, which applies them between scans |
| The runtime's socket knows `run`, `stop`, `reset`, `clearstats`, `apply` only | `plc_control.c` | A new `set` command (step 4) |
| The HMI already sends commands to the runtime in a worker thread | `plc_ctl.c` | Reused for `set` |
| LVGL has arc, bar, scale, chart, image, keyboard, message box; fonts 14, 16, 24 | `lv_conf.h` | Gauge = scale + arc, trend = chart. Bigger fonts: §12 decision 3 |
| LVGL image decoders (PNG, JPG, BMP) are off; no file system driver | `lv_conf.h` | Pictures in the display's own raw format, converted in the browser (§12 decision 5) |
| Web: React, Bootstrap, no drag-and-drop library | `web/package.json` | Drag with plain pointer events, no new package |
| Settings live in `/etc/plc/*.json`, checked and written by `plc-firmware` | design 03 and others | `screens.json` the same way |

## 4. Parts

| Part | Change |
|---|---|
| `screens-common/` (new) | `screens_config.c/h`: read, check, write `screens.json`; shared by `plc-firmware` and the HMI (like `mqtt-common`) |
| `plc-firmware` | `GET/PUT /api/screens`, `GET/PUT /api/screens/pictures/<name>`; checks; writes the file |
| `miniplc-hmi` | `screens_view.c`: builds the current page from the file, updates its objects, page bar and list, reloads when the file changes; Yes/No and number keypad for writes |
| `plc-runtime` | Command `set <variable> <value>`: checked, queued, taken by the exchange thread, applied at the start of the next scan |
| Web | Page **Screens**: page list, toolbox, canvas, object settings, preview, save; picture conversion |
| Tests | `tests/screens/`: config checks, REST, HMI pictures (`hmi_shot`), runtime `set`, end to end on the Pi, jitter gate |

## 5. File: `/etc/plc/screens.json`

```json
{
  "version": 1,
  "pages": [
    { "name": "Pump station 1",
      "objects": [
        { "type": "text",   "x": 8,   "y": 4,  "w": 300, "h": 30, "text": "Pump station 1", "size": 24 },
        { "type": "number", "x": 8,   "y": 40, "w": 160, "h": 60, "tag": "modbus1.level", "label": "Tank level", "decimals": 2 },
        { "type": "lamp",   "x": 8,   "y": 110,"w": 160, "h": 30, "tag": "io.do1", "label": "Pump 1 running", "onColor": "#4caf50", "offColor": "#4a515c" },
        { "type": "bar",    "x": 340, "y": 40, "w": 300, "h": 50, "tag": "modbus1.level", "min": 0, "max": 5 },
        { "type": "button", "x": 8,   "y": 160,"w": 160, "h": 50, "tag": "plc.start_p2", "label": "Start pump 2", "action": "set", "value": 1 },
        { "type": "input",  "x": 180, "y": 160,"w": 160, "h": 60, "tag": "plc.setpoint", "label": "Set point", "min": 0, "max": 5, "decimals": 2 }
      ] }
  ]
}
```

- Positions and sizes in display pixels, inside 716 x 400; at least 8 x 8. Objects are drawn in
  the order of the list, so a later one lies on top.
- The full list of keys per type, their limits and defaults: `screens-common/screens_config.h`.
- Mode 0644: it holds no secrets. Pictures in `/etc/plc/screens/<name>.bin`.
- Written only by `plc-firmware` after its checks, all at once (temporary file, then rename), so
  the display never reads half a file.

## 6. Objects

| Type | Shows | Settings | Tag |
|---|---|---|---|
| Text | fixed text | text, size, color | none |
| Number | value, unit, quality chip | label, decimals, size | any number tag |
| Text value | a string tag | label, size | string tags (`meter1.id`, ...) |
| Lamp | a colored circle and label | colors for on and off | BOOL tag, or a number with a limit |
| Bar | a bar between min and max | min, max, color | number tag |
| Gauge | a dial with needle | min, max, color bands | number tag |
| Trend | a line of the last minutes | min, max, minutes (§12 decision 4) | up to 4 number tags |
| Picture | an image | picture file | none |
| Button | a button | label, action (§12 decision 1) | `plc.*` BOOL or number |
| Number input | value; tap opens a keypad | label, min, max, decimals | `plc.*` number |

- An object whose tag is not good shows its last value dimmed, with the quality chip, as on
  the Protocols page. A tag that does not exist shows "--" and "no tag".
- Text sizes in pixels: 14, 16, 24, 32, 48 (§12 decision 3); default 16.
- At most 64 objects per page (§12 decision 8).

## 7. Writing a PLC variable

```
 tap button / enter number
   -> limits checked in the HMI (min, max, type)        refused: says why, nothing sent
   -> "Set plc.setpoint to 3.50 m?"  Yes / No
   -> HMI worker thread: "set plc.setpoint 3.5" to /run/plc-runtime.sock
   -> plc-runtime control thread: variable exists, is plc.*, type, range -> one slot (lock free)
   -> scan thread: takes it at the start of its next cycle, keeps the old value
   -> answer "ok" or the reason; the question closes, or shows "Not done: ..."
```

- Only `plc.*` variables of the applied program. Inputs (`io.di*`), outputs (`io.do*`) and
  driver tags are never written from the display.
- If the PLC is stopped, in fault or not running, buttons and inputs are grayed out.
- The program may overwrite the variable in the same scan: a value the program writes every
  scan cannot be set from the display. The web editor says so; it is normal PLC behavior.
- The limits are checked twice: by the HMI before asking, by `plc-firmware` when the page is
  saved (min < max, inside the variable's type).
- Every write is logged by the runtime (time, variable, old and new value, "display").

## 8. Display

- Only the current page's objects exist; moving to another page deletes them and builds the
  new ones (memory stays small with 128 pages).
- Tags are read every 500 ms while Screens is on screen (§12 decision 7); nothing is read
  when another page is shown, except trend samples (§12 decision 4).
- The file is checked once a second (time stamp); a change rebuilds the current page, or the
  first page if the current one is gone.
- Page bar: ‹, name and "page n of m", list, ›. The list shows every page; tap to jump.
- The display remembers the last page while it runs.
- No pages: "No screens set up", as now.

## 9. Web page

- **Screens** in the left panel under **Configuration**, below **PLC** (user 2026-12-18).
- Top: page picker, Add page, rename, move up or down, delete (asks first); "n of 128 pages".
- Left: toolbox; drag an object onto the canvas. Middle: the canvas at the display's size,
  live values from `/api/tags/values`. Right: the selected object's settings; arrow keys move
  it by 1 pixel, with Shift by 10.
- Objects snap to the canvas edges; they cannot leave it.
- **Preview** shows the page as the display draws it; **Save to device** checks, then sends.
  Leaving with unsaved changes asks first.
- Pictures: PNG or JPG chosen in the browser, scaled to the size of the object and converted to
  the display's format before upload (§12 decision 5).

## 10. Steps

| # | Step | Test |
|---|---|---|
| 1 | `screens_config`: read, check, write the file; limits | host unit test: every check, round trip |
| 2 | REST `/api/screens` and pictures | REST test on the PC stack (`stack.sh`) |
| 3 | HMI viewer: Text, Number, Text value, Lamp, Bar, Gauge; page bar, list, reload | `hmi_shot` pictures of a test file; host test with the test pool |
| 4 | Trend and Picture | `hmi_shot` pictures; memory measured |
| 5 | `plc-runtime` `set` command | `tests/plc/run_host_test.sh` with new cases (type, range, unknown, stopped); jitter gate |
| 6 | HMI Button and Number input: limits, Yes/No, keypad, answer | host test with a test runtime socket; pictures |
| 7 | Web editor | browser check: drag, settings, pages, preview, save, errors |
| 8 | On the Pi: end to end with a PLC program and the Modbus simulator; jitter gate; docs | ALL PASS |

Each step is committed when its test passes.

## 11. Risks

| Risk | Answer |
|---|---|
| A tap changes a running process by mistake | Yes/No question, limits, writes only to `plc.*`, grayed out unless the PLC runs |
| A write delays the scan | One slot read by the scan thread: two atomic loads when nothing is waiting, one cell copied when something is; jitter gate in step 8 |
| Many objects make the display slow | 64 objects per page, only the current page built, reads every 500 ms; measured in step 3 |
| Pictures fill memory or the SD card | Size limits per picture and in total (§12 decision 5) |
| The display reads a half-written file | Written with rename; the display keeps the old page if the file does not pass the checks |
| A tag used on a page is removed later | The object shows "no tag"; the web editor marks it |
| The canvas and the display differ | The web preview uses the same sizes and fonts; checked with `hmi_shot` pictures of the same file |

## 12. Decisions (all approved as recommended, 2026-12-18)

| # | Question | Recommended | Alternatives |
|---|---|---|---|
| 1 | What a button does | **Set a value** (for example 1) **or toggle** a BOOL | Also "hold" (1 while pressed, 0 on release): no Yes/No possible, so later |
| 2 | Which PLC variables may be written | **Any `plc.*` variable of the applied program**, with min/max on the object | Only variables marked "writable from Screens" in the PLC project (more work in the PLC editor) |
| 3 | Text sizes | **Add 32 and 48** for big numbers (LVGL ships them, no download, about 150 kB more) | Only 14, 16, 24 as today |
| 4 | Trend history | **In the display's memory, last 10 minutes, 1 sample a second, sampled even when another page is shown; lost on restart** | Saved on the SD card (wear); only while the page is shown |
| 5 | Pictures | **Converted in the browser to the display's raw format; at most 716 x 400, 1 MB each, 8 MB in all** | Switch on LVGL's PNG decoder (in its source, no download; slower, more memory) |
| 6 | Canvas size | **716 x 400**, the display's page area | Full 800 x 480 with no side menu (a full-screen mode, later) |
| 7 | Update rate on the display | **500 ms** | 200 ms (more CPU), 1 s |
| 8 | Objects per page | **64** | 32, 128 |
| 9 | Web menu | ~~Own entry "Screens"~~ **Changed by the user 2026-12-18: under Configuration in the left panel, below PLC** | Own entry |

## 13. Results and what turned out differently

### Step 1: the file and its checks, done 2026-12-18

- `recipes-miniplc/screens-common/screens_config.c/h`: `scr_parse`, `scr_load`, `scr_to_json`,
  `scr_save` (`.new`, fsync, rename, mode 0644 whatever the umask), `scr_page_objects`. One
  allocation for all objects; a config that fails its checks is left empty, never half filled.
- Errors name the place: `pages[1].objects[1].max: must be more than min`, so the web editor can
  select the object.
- Keys that do not apply to a type are ignored and not written back. Numbers are written in their
  shortest form (`0.1`, not `0.10000000000000001`). Colors are written in lower case.
- Text is UTF-8 without control characters (`°C`, `m³`, `€` pass). Whether the display's font has
  a character is not checked here.
- A full file (128 pages of 64 objects) is about 1.6 MB, under the 4 MB limit, and loads.
- `tests/screens/run_host_test.sh`: **118 checks, all pass** (address and undefined-behavior
  sanitizers). Checked that the test catches faults: with the `plc.*` check, `min < max`, the right
  edge, the file mode, control characters or the clean-up after an error removed, it fails.


### Steps 2 to 8, done 2026-12-18

What turned out differently from the plan above:

- **Routes are POST**, as everywhere else in the firmware: `GET`/`POST /api/screens`,
  `GET /api/screens/pictures`, `GET`/`POST`/`DELETE /api/screens/pictures/<name>`. The firmware also
  checks against the tag table on save: a toggle needs a BOOL, a set value and an input's min and
  max must fit the variable's type, an input on a BOOL is refused ("use a button"), and a picture
  must be on the device. A picture a saved page uses cannot be deleted (409).
- **Pictures**: `<name>.bin` in `/etc/plc/screens/`, "FXP1" header, then RGB565 and an alpha
  plane (LVGL's RGB565A8), made in the browser from a PNG or JPG at the object's size, aspect
  kept. The display shows it centered, cut at the object's edges. 1 MB each, 8 MB in all.
- **Writes go to the scan thread, not the exchange thread.** `set plc.<name> <value>` on the
  runtime's socket: the control thread finds the variable in the program running (by name,
  case ignored, since IEC names ignore case and tags are lower case), checks type and range and
  that the PLC runs, and puts it in one slot. The scan takes it at the start of its next cycle
  (before the program runs) and keeps the old value; the control thread waits for that (1 s at
  most) and logs `[PLC] plc.sp set to 4.19999980926514 (was 0)`. A program change in between
  writes nothing and says so. Only one value at a time; the display sends one per Yes.
  Status tags of the runtime (`plc.state`, `plc.running`, ...) are not program variables and
  are refused.
- **Toggle** is a `set` of the opposite of the value the display shows. The display only
  allows it while that value is good.
- **Quality chips**: Number, Text value, Number input and Gauge always show it; Lamp and Bar
  only when not good; a Button only when its variable is missing; a Trend says "no value" when a
  line has no good value now. A value that is not good is dimmed.
- **Bars** also take a unit and decimals (without them a bar showed `1.683968 m`).
- **Web editor** (`web/src/pages/Screens.jsx`, `components/screens/`, `domain/screens.js`): the
  canvas draws each object as `screens_view.c` does (sizes, colors, chips), live from
  `/api/tags/values`; the trend keeps its own samples while the page is open. Besides what §9
  lists: "to front" and "to back" (objects are drawn in list order), Del removes, Esc deselects.
  The browser's Back button does not ask about unsaved changes (the router has no blocker);
  closing or reloading the tab and the menu links do.

Tests:

- `tests/screens/run_host_test.sh` (PC): 118 file checks and 34 REST checks against the real
  firmware in the sandbox of `mqtt/host/stack.sh`. **All pass.**
- `tests/screens/run_hmi_test.sh` (PC): the real `screens_view.c` and LVGL drawn into pictures
  (`hmi_shot`, address and undefined-behavior sanitizers) with a test pool and a fake runtime
  socket: all objects, page list, a broken file keeps the pages, a new one is read within a
  second, keypad limits, the question, the runtime's refusal shown, buttons and inputs grey while
  the PLC is stopped. **15 checks, all pass.**
- `tests/plc/run_host_test.sh`: 14 new runtime checks for `set` (REAL, BOOL, UINT used by the
  program, every refusal, a mixed-case name, refused while stopped, the log). **68/68 pass.**
- Web: checked in the browser against the PC stack: drag from the toolbox, move, resize, arrow
  keys, settings, live values, preview with the page bar, a save the device refuses (page and
  object named, the object selected), a picture uploaded and drawn the same by the display's
  code, a picture in use not deleted, leaving with changes asks.
- `tests/screens/run_screens_test.py` (Pi, 2026-12-18, plc-runtime r2, plc-firmware r24,
  miniplc-hmi r36, mini-plc-web r15): a test program, pages and a picture saved through nginx,
  the display read them within 2.3 s, the firmware's refusals, `set` as the display sends it with
  the program using the values, every refusal, the runtime's log, refused while stopped.
  **26/26 pass.** The device's PLC files, pages and run state are put back.
- Jitter gate on the Pi (2026-12-18, `run_jitter_test.py --runtime --minutes 3`, the real
  plc-runtime r2 with 2684 instructions, every load): 18454 cycles, latest start 246 us, no
  missed cycle, scan 425 us on average, 587 us at most. **PASS.**
