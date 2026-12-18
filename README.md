# DearFDCAN_Web

**▶ Run it online: <https://pe3uctop.github.io/DearFDCAN_Web/>** (Chrome/Edge, adapter plugged in, nothing to install)

FDCAN viewer for the web, in the spirit of PCAN-View: Dear ImGui user interface, WebUSB transport and the
GS-USB (candleLight / CANable style) and PEAK PCAN-USB FD protocols over WebUSB, plus SLCAN (Lawicel / CANable slcan firmware)
over Web Serial, compiled to WebAssembly with Emscripten. It runs in a Chromium-based browser (WebUSB and Web Serial are not
available in Firefox/Safari) and talks to the adapter directly, no driver or native application needed.

## Features

- Classic CAN and CAN FD (BRS, ESI), standard and extended IDs, remote frames.
- **Two adapter families**: gs_usb (candleLight / CANable and compatible) and PEAK PCAN-USB FD (VID 0C72, PID 0011..0014, one CAN port);
  the protocol is chosen from the USB ids and adapters of both families can be used side by side.
- **ElmueSoft CANable 2.5 extensions of gs_usb** (used automatically when the firmware offers them, can be switched off per adapter): compact
  messages instead of 80 byte frames, several frames per USB transfer ("blobs"), tx echoes by marker, error reports (bus state, error counters,
  decoded error flags, shown in the trace and in the device pane), bus load in percent, text messages of the firmware, board information,
  the real bit-timing limits of the data phase, the 120 Ω termination switch and up to eight hardware ID filters in the adapter.
- **PEAK PCAN-USB FD reports**: error and status records (bus state, error counters, error type, shown like the Elmue reports), bus load, and
  the adapter's calibration records (its clock, sent about once a second), from which the drift and the spread of the adapter's clock are shown.
- **Clock synchronisation** of gs_usb adapters with hardware timestamps: once a second the adapter's clock is read (`GS_USB_BREQ_TIMESTAMP`),
  the round trip of each request brackets the moment it was latched, and a line fitted through the samples with the shortest round trips gives
  the offset and the drift of the adapter's quartz against the browser clock. The Devices window shows the drift in ppm and the **spread** of the
  samples around the line (rms and worst case in µs), the accuracy the frame times can have.
- **Serial SLCAN adapters** through Web Serial (**Add Serial Port**): the CANable 2.5 firmware dialect (CAN FD, exact bit timing from the
  adapter's own limits, listen-only and loopback modes) and classic Lawicel adapters (fixed bit rates, no FD); the dialect is detected with
  the `V` command or chosen by hand. USB and serial adapters can be mixed.
- **Several adapters at once** (up to 8 CAN channels in all). Every adapter gets a device number (1, 2, ...: the smallest free one when it is
  added, kept while it is there), and every channel its own bit timing, mode and statistics; frames of all adapters are received simultaneously.
- **Multi-channel gs_usb adapters** (e.g. CANable 2.5 boards with 2 or 3 CAN ports, candleLight boards with several channels): the
  channels are numbered under their adapter like the ports of a USB hub, `N.1`, `N.2`, ... (a single-channel adapter is just `N`), in the
  Devices window, the tables, the trace, the transmit lists, the event log and the benchmark report. The Devices window has one row per
  adapter with its USB / serial description and connection, and a row per channel below it with the CAN state and Start / Stop; the
  information pane shows the adapter's description once and then the selected channel. The further channels are opened automatically
  after the first, closed and removed with the adapter, and have their own bit timing, start / stop, statistics and rows. In the Elmue protocol each channel has its own USB interface and
  endpoints; in the gs_usb protocol all channels share the endpoints of the first and the frames are told apart by their channel byte. The
  protocol choice is the adapter's (all its channels switch together). PEAK adapters with several ports are not supported.
- **Devices menu**: add a USB adapter or a serial port, start / stop all channels. The **device table** sits right under the menu bar,
  one row per adapter and per channel: number, adapter, serial number, state, and its **settings** in a table of their own (protocol, nominal
  and data bit rate with sample point, CAN FD, listen-only / loopback, timestamps, bus off recovery, termination). They can be changed while
  the channel is stopped; while it runs they are shown as text, with the bus state and load. Connect / Disconnect / Start / Stop / remove
  in the row. **...** (or a click on the selected row) opens the device's own window: adapter name, manufacturer, serial number, VID:PID,
  USB and device revision, firmware / hardware version, CAN channel count, CAN clock, feature flags, endpoints, USB counters, the bit timing
  details (prescaler, segments), the hardware filters and the GPIO pins.
- **GPIO pins** (CANable 2.5 firmware 0x261213, Elmue protocol): pins of developer boards as output low / high or input without pull,
  with pull-down or pull-up, their level (read once or every 0.5 s), the adapter's reason when it refuses a pin (CAN, LED, termination,
  USB, SWD, quartz and reset pins); the state of the BOOT0 pin and, with a confirmation, disabling it (option bytes).
- **Workspace**: three windows, **RX** (every frame in order: filter by ID and by device, pause, auto-scroll), **RX statistics** (one row per
  device and ID with count, cycle time, changed bytes highlighted) and **TX history** (the sent frames and the periodic jobs). They have the same
  columns (Time, Dev, Dir, CAN ID, Type, DLC, Len, Count, Cycle, Data, Info) and sorting; the Dev column (and the device filters) appear
  once a second channel was started (with one running channel they are hidden), and then stay until the page is reloaded. The windows are placed once and stay where they are put
  (View > Tile ... makes them follow the browser window).
- **Time format** (View menu): seconds since the page was loaded, Unix epoch, or local date and time `yyyy-mm-dd hh:mm:ss.uuuuuu`.
- **Sending**: TX > **Send message...** opens the composer at the mouse; a click on the selected row of any table (or a double click, or
  "Use as template" in its right-click menu) opens it with that frame as the template. Single frames, bursts with a counting byte, periodic jobs.
- **Benchmark** (View menu): a transmit stress test. One adapter (the sender) sends numbered frames with IDs of their own, as fast as its
  tx echoes allow (at most the chosen number of frames waiting for their echo) or at a fixed rate; an optional second adapter on the same bus (the
  receiver) counts what arrives. The result: frames sent / echoed, frames per second, payload rate, the share of what the bit rates allow
  (computed from the frame length, no stuff bits), frames lost, the longest gap at the receiver, transmit errors; **Copy result** puts it on the clipboard.
  With one adapter only the echoes are counted (the adapter says the frame was on the bus, not that anyone acknowledged it).
  With a receiver, "lost" means frames that never arrived and "echoes missing" frames that arrived without an echo (adapters drop echoes under load);
  the as-fast-as-possible mode then also counts the receiver's frames as done. As fast as possible has two pacings: **keep the worker's queue full**
  (the default: the page keeps e.g. 1000 frames waiting in the worker, which hands them to the adapter as fast as it takes them, so the rate is the
  adapter's in one run; the worker reports how many frames it took about 60 times a second), or a **window of echoes** (no more frames than the window
  wait for an echo; the page refills it once per display frame, so the rate is about window / the page's round trip); a fixed rate does not depend on either. The worker fills the transmit queue of a gs_usb (Elmue) adapter only as far as it has room:
  64 frames, or with a firmware that reports a transmit ring in its board info (`TxQueueBytes`) by bytes (8 + the data rounded up to 4 per frame,
  72 bytes kept free, at most 250 frames); "Frames on the adapter at most" limits it further for a run (0 = no limit).
  "USB transfers in flight" (1..4) lets the worker send the next TX blob before the browser reported the previous one done, so a late report
  does not leave the adapter without frames; "find the maximum" can end with queue-full runs with 1, 2 and 3 transfers in flight. **Find the maximum** runs fixed-rate tests of a few seconds that grow by 30 % while
  nothing is lost, then halve the interval to the first rate with losses; the result is the highest rate the sender takes without losses (optionally
  once each for the whole queue and fewer frames: 64 and 32 with a ring, else 32 and 16), with a table of all runs (rate, frames on the bus, loss,
  missing echoes, queue full time, frames per transfer, how long a USB transfer took on average and at most)
  for comparing firmware builds; optionally every variant again without tx echoes, and then echo-paced runs with windows 50, 100, 150 and 200.
  **Without tx echoes** (gs_usb in the Elmue protocol, a receiver needed): the frames go with marker 0, so the adapter sends no echo; the worker
  then cannot count the adapter's queue, a blob holds at most 64 frames (255 with a ring), and the firmware's own back pressure decides the rest:
  a ring firmware keeps a transfer waiting (NAK) until its frames fit, which the report shows as transfer time, not as an error.
  The report names both adapters with MCU, board, firmware version and bit timing (prescaler and quanta).
- **Event log** (View menu): connections, BUS ON/OFF, device losses with the reason, warnings and errors of the USB transport.
  It is kept in the browser's `localStorage` (600 lines), so the lines of the previous session can be read after a reload; **Copy all**
  puts the text on the clipboard.
- **Transmit**: composer, burst, periodic jobs with optional auto-increment byte, history of sent frames; the target is one
  adapter or all adapters that are BUS ON, and jobs and history entries remember it.
- Bit timing: automatic BRP/segment calculation from the adapter clock for a target bit rate and sample point (nominal and data phase), manual override.
- Cycle times and trace timestamps use the adapter's hardware timestamps when the firmware supports them.
- Initial bit rate / sample point can be passed in the URL (see below).
- Whole application can be shipped as one self-contained `index.html`.

## Architecture

```
 page (index.html)                         dedicated Worker (usb_worker.js)
 ┌──────────────────────────┐   postMessage   ┌──────────────────────────────────────────┐
 │ Dear ImGui UI (wasm)     │ ──commands────▶ │ one Device context per adapter (dev 0-7):│
 │ app_ui / main            │   (dev, epoch)  │  • owns its USBDevice                    │
 │ webusb_bridge (EM_JS)    │ ◀──snapshots─── │  • 6 concurrent transferIn slots         │
 │ device slots, id table,  │   (transfer,    │  • ordered control queue, bounded TX    │
 │ trace views              │    no copy)     │  • watchdog, recovery, unplug handling   │
 └──────────────────────────┘                 │ can_core (one shared wasm module)        │
                                              │  • parses gs_usb frames of all adapters  │
                                              │  • ID table keyed by (device, ID)        │
                                              │  • trace queue, cycle times              │
                                              │  • clock mapping per adapter             │
                                              └──────────────────────────────────────────┘
```

- The page never sees individual frames of a busy bus. The worker core aggregates them and publishes a
  *snapshot* about every 16 ms: the changed ID rows (latest state, so updates of one ID coalesce) and the new trace entries.
- Flow control is credit based: at most 4 snapshots may be unacknowledged. If the page is slow the core keeps
  aggregating (bounded memory) instead of queueing frames.
- Adapters are isolated from each other: every one has its own receive slots, control and TX queues, watchdog and statistics, so a
  hung or unplugged adapter does not delay the others. Only the matching of permitted devices (`getDevices()`) is serialized.
  All commands carry the device number, and every worker message carries the device number and the `epoch` of that connection,
  so messages of an older connection of a slot are discarded.
- **Serial adapters** have a second, I/O-only worker, `serial_worker.js`, started on first use. It owns the `SerialPort` objects (open, read loop,
  ordered writes, DTR/RTS) and nothing else; the page connects it to the CAN worker with a `MessageChannel`, and the bytes it reads travel to
  the CAN worker as transferred `ArrayBuffer`s. The CAN worker (`usb_worker.js`, which therefore does more than USB I/O: it also hosts the core and
  publishes the snapshots) keeps one context per slot for serial adapters too (`SerialDevice`), stages the bytes into the same core, and turns the
  core's reply tokens into command acknowledgements. USB transfers do not take the extra hop. An SLCAN adapter has no hardware timestamps:
  frame times are the arrival times of the serial chunks, spread over the interval since the previous chunk.
- No `SharedArrayBuffer`, `Atomics` or pthreads: only `postMessage` with transferred `ArrayBuffer`s, so no COOP/COEP headers are needed.
  (`MessageChannel` and transferable buffers work over plain `http:` too; WebUSB and Web Serial themselves need `https:` or `localhost`.)
- `requestDevice()` is window-only, so the page asks for the permission (browser chooser) and the worker opens the permitted device
  by VID/PID/serial. The page keeps the picked `USBDevice` in a slot, so a disconnected adapter can be reconnected without the chooser.

## Requirements

| What | Tested with |
|---|---|
| Emscripten SDK | 6.0.10 (`emsdk-exec.sh` sources `/opt/Emscripten_SDK/emsdk_env.sh`, adjust the path for your machine) |
| Dear ImGui | 1.93.0, git submodule `libs/imgui` (tag v1.93.0); another copy with `IMGUI_DIR` (see `Makefile`) |
| CMake | 3.20 or newer (3.28 used); GNU make 4.3 for the `Makefile` front-end |
| Python 3 | 3.12 (standard library only, used by `pack_worker.py`) |
| Browser | Chromium-based (Chrome/Edge) with WebUSB / Web Serial, served over `https://` or `http://localhost` |
| Adapter | GS-USB compatible firmware (candleLight FD style; hardware timestamps need the `HW_TIMESTAMP` feature), a PEAK PCAN-USB FD family adapter, or an SLCAN adapter on a serial port (the last two are not tested on real hardware, see the change history) |

On Linux the adapter usually needs a udev rule that grants your user access to the USB device. PEAK adapters are claimed by the
`peak_usb` / `pcanfd` kernel driver (Linux) or the PEAK driver (Windows) as soon as they are plugged in; WebUSB can use them only when that
driver is not bound to the device (unbind it, or use WinUSB/Zadig on Windows).

## Build

```sh
make -j                        # single (default): build/single/index.html, one self-contained file, also copied to docs/index.html
make -j MODE=multi             # build/multi/: index.html index.js index.wasm usb_worker.js serial_worker.js webusb_io.js webserial_io.js can_core.js can_core.wasm
make serve                     # serve the selected mode on http://localhost:8000/
make test                      # native tests (CTest, sanitizers) and, if build/multi exists, the worker tests
make clean                     # remove build/
make help                      # all variables
```

The `Makefile` is a front-end for CMake (`emcmake cmake -S . -B build/em`, then `cmake --build build/em --target single`, or `multi`); both
modes come from one build tree, so Dear ImGui is compiled once, and both can coexist. The native tests alone:
`cmake -S . -B build/native && cmake --build build/native && ctest --test-dir build/native`.

`single` builds the CAN core with `-sSINGLE_FILE`, packs its glue together with `webusb_io.js` and `usb_worker.js` into a string
(`pack_worker.py`), packs `webserial_io.js` and `serial_worker.js` into another one and embeds both into the page, which starts the workers
from Blob URLs. Deploy `index.html` alone. `multi` keeps the workers and the two transport libraries as separate files (the workers load the
libraries with `importScripts`); deploy all nine files from one directory.

**GitHub Pages.** The single build is copied to `docs/index.html` (plus an empty `docs/.nojekyll`), the folder GitHub Pages serves.
Build, commit `docs/` and in the repository settings choose *Pages → Deploy from a branch → `main` / `/docs`*; the page is then available
over HTTPS, which WebUSB requires. `make clean` does not touch `docs/` (override the folder with `make DOCS=...`).

Layout of the build directory: `build/<mode>/` holds the results, `build/obj/` the compiled objects (shared by both modes, so
Dear ImGui is compiled only once and a changed source recompiles just itself), `build/tmp/<mode>/` intermediates.
The page and the core are built with `-O2`; override with `make OPT="-O0 -g"` for debugging. `IMGUI_DIR`, `BUILD` and `EMSDK_EXEC` can be set the same way.

Serve the result over HTTPS or `http://localhost` (WebUSB needs a secure context), for example with `make serve`
(or `python3 -m http.server 8000` inside the output directory).

Do not rely on `file://`. If the page has a Content-Security-Policy, it must allow `worker-src blob:` for the single-file build.

## Usage

1. Open the page and choose **Devices > Add USB device...** (or **Add serial port**), pick an adapter in the browser dialog.
   Repeat for every further adapter (up to 8); each gets the next free device number.
2. Set the bit rates and switches in the adapter's row of the device table (**...** opens the details), then press **Start** in its row
   (or **Devices > Start all channels**). The channel counts as open only after the adapter acknowledged the mode request.
3. Watch **RX** and **RX statistics** (the `Dev` column and the device filter tell the adapters apart; hover a device number to see
   which adapter it is). **TX > Send message...** (or a click on a selected frame) opens the composer; pick the target with **Send via**.

An adapter that was unplugged or disconnected stays in the list as *Disconnected*; **Connect** reopens it without the browser dialog,
**Remove** forgets it and frees its number. Picking an adapter in the dialog that already has a number reconnects that slot.

The menu bar shows live transport counters: connected adapters and how many are BUS ON, parsed frames, dropped trace entries and
missing snapshots. Per-adapter USB rate, frame count, errors, dropped TX frames and watchdog recoveries are in the information pane.

### URL parameters

Bit rate and sample point can be preset in the query string; they are used as the targets of the automatic timing calculation
and become the defaults of every adapter you add (each adapter can still be changed on its own).

```
index.html?baudrate=500k&sample_point=87.5&data_baudrate=2M&data_sample_point=75
```

| Parameter | Meaning | Accepted forms |
|---|---|---|
| `baudrate` | nominal bit rate | `500k`, `500kbps`, `2M`, `500` (kbit/s if < 10000), `500000` (bit/s); 10 kbit/s .. 12 Mbit/s |
| `sample_point` | nominal sample point | `87.5`, `87.5%`, `0.875`; 50 .. 95 % |
| `data_baudrate` | CAN FD data phase bit rate | as `baudrate` |
| `data_sample_point` | CAN FD data phase sample point | as `sample_point` |

Invalid values are ignored (the default stays) and reported in the browser console as `[URL] ignored invalid ...`.
Defaults: 500 kbit/s at 87.5 % nominal, 2000 kbit/s at 75 % data. The bit rate is applied in whole kbit/s.

## Source layout

The project is split into libraries (`libs/`) and the monitor that uses them (`apps/dearfdcan_web/`); the reasons and the plan are in `DECISIONS.md`.
For work it is divided into four blocks (WebUSB, WebSerial, CAN device drivers, GUI) with their files, interfaces, tests (`make test BLOCK=…`)
and open items in `BLOCKS.md`.
Layers, from the bottom: `emscripten-webserial` (transport, stand-alone) · `can-core` (types) → `can-protocols` (what the adapters speak) →
`can-engine` (the worker core) and `can-adapters` (one driver per adapter) · the monitor. The CAN libraries have no browser code and are
unit-tested natively.

| File | Role |
|---|---|
| `apps/dearfdcan_web/main.cpp` | GLFW/ImGui setup, main loop, wiring of bridge callbacks |
| `libs/browser-clipboard/browser_clipboard.js` | The browser's clipboard for Dear ImGui (Emscripten's GLFW has none): the text of `paste` events, `writeText` with an `execCommand` fallback, a refused text waits for the next click / key press or `copy` event; test `tests/test_browser_clipboard.js` (mock browser) |
| `apps/dearfdcan_web/clipboard.cpp/.h` | Gives ImGui that clipboard (`Platform_Set/GetClipboardTextFn`) and the text next to the Copy buttons ("Copied" / "click again") |
| `apps/dearfdcan_web/benchmark.cpp/.h` | The logic of the Benchmark window (pacing by tx echoes or a fixed rate, bus time of a frame, evaluation); `tests/test_benchmark.cpp` |
| `apps/dearfdcan_web/ui/` | One file per window and the shared frame table (`ui/ui_sources.cmake` lists them) |
| `apps/dearfdcan_web/app_ui.cpp/.h` | Menu bar and layout, adapter slots (`DeviceSlot`: the adapter's state and the user's settings, plus its driver), snapshot ingestion, URL parameters |
| `libs/can-adapters/can_adapter.cpp/.h` | Adapter drivers (gs_usb with Elmue, PEAK, SLCAN) over the `ITransport` interface: capabilities, start / stop sequences and their acknowledgements, bit-timing limits, transmit frames, bus reports; no UI and no Emscripten code |
| `apps/dearfdcan_web/url_params.h` | Parsing of the URL parameter values |
| `apps/dearfdcan_web/webusb_bridge.cpp/.h` | Page side of the worker link (EM_JS): device slots, device events, snapshot validation, per-adapter statistics |
| `apps/dearfdcan_web/usb_worker.js` | CAN worker: one context per adapter (`Device` is the common USB part, a `UsbPort` of `webusb_io.js` connected to the page's messages and to the core; `GsUsbDevice` (clock requests, Elmue echoes) and `PcanDevice` (firmware handshake, calibration statistics) are the protocol classes; `SerialDevice` stages the bytes from `serial_worker.js` and matches command acknowledgements), hosts the core, snapshot publishing |
| `apps/dearfdcan_web/serial_worker.js` | Serial worker: a thin shell around `webserial_io.js` (Web Serial I/O only), linked to the CAN worker by a `MessageChannel` |
| `libs/can-engine/can_core.cpp` | Worker wasm module: frame parsing, ID table keyed by (device, ID), trace queue, per-adapter clock mapping |
| `libs/can-core/can_protocol_common.h` | Protocol independent definitions: `CanMessage`/`CanPayload`, `CanBittiming`, `CanProtocolType`, DLC helpers, bit-timing calculation, `kMaxDevices` |
| `libs/can-protocols/can_protocol_gsusb.cpp/.h` | gs_usb (candleLight / CANable): control requests, structures, bulk frame parsing and building |
| `libs/can-protocols/can_protocol_elmue.cpp/.h` | The ElmueSoft CANable 2.5 extension of gs_usb: message/blob parsing, frame building with echo markers, error decoding, board info, host filters, mode flags |
| `libs/can-protocols/can_protocol_pcan.cpp/.h` | PEAK PCAN-USB FD (uCAN): packed command/record structures, command transfers (clock, options, bit timing, filter, bus on/off), record stream parsing with reassembly across transfers, frame building, bit-timing limits |
| `libs/can-protocols/can_protocol_slcan.cpp/.h` | SLCAN (Lawicel / CANable slcan firmware): line stream parser (frames and command replies), frame lines, `V` answer parser, start/stop command sequences |
| `libs/can-protocols/can_protocol.cpp/.h` | Umbrella header and the `CanProtocolHandler` facade: the single entry point the UI and the core use, forwards to the protocol backend |
| `libs/can-engine/can_wire.h` | Snapshot format shared by the page and the worker core |
| `libs/webusb-io/webusb_io.js` | The WebUSB transport (`UsbPort`): finding and opening a permitted device, receive slots with generations, recovery, ordered control / command transfers, transmit queue, watchdog; no CAN protocol, no wasm, no `postMessage`; see its README |
| `libs/webserial-io/webserial_io.js` | The Web Serial transport (`SerialConnection`): open with DTR/RTS, read loop that survives recoverable stream errors, ordered writes with acknowledgements; see its README |
| `libs/emscripten-webusb/` | WebUSB for any Emscripten program: `webusb.h` (devices, open, control / bulk OUT transfers with completion callbacks, receive callbacks) and `library_webusb.js` on top of `webusb-io`; its own API modelled on WebUSB, no libusb compatibility; with its own test and README. The monitor does not use it (its workers use `webusb-io` directly) |
| `apps/dearfdcan_web/WORKER_PROTOCOL.md` | The messages between the page, the CAN worker and the serial worker |
| `libs/emscripten-webserial/` | Standalone Emscripten library: Web Serial ports as `/dev/ttyWeb0..7` device nodes (POSIX `read`/`write`/`poll`/termios), with its own test; not used by the monitor itself, see its README |

Tests (`tests/`, they need no adapter and no browser):

| File | Role |
|---|---|
| `tests/test_elmue.cpp`, `tests/test_clock_sync.cpp`, `tests/test_pcan_records.cpp` | Unit tests of the protocol layer and the core (Elmue messages, blobs, echoes and a fuzzer; the clock fit against a simulated drifting clock; PEAK records and options), natively under ASan / UBSan |
| `tests/test_app_ui.cpp` | Headless test of the adapter sequences driven by `AppUI` (open, capabilities, start, acknowledgements, stop, transmit, reports) for gs_usb (legacy and Elmue), PEAK and SLCAN, with the real Dear ImGui and a recording stand-in for the bridge, natively under ASan / UBSan |
| `tests/test_webusb_io.js`, `tests/test_webserial_io.js` | The transport libraries against a mock `USBDevice` (matching, receive slots and generations, recovery, loss, ordered control transfers, transmit queue, watchdog) and a mock `SerialPort` on Web Streams (open, signals, reading, ordered writes with acknowledgements, close during open, loss), under Node |
| `libs/emscripten-webusb/test/` | `test_webusb.c` + `run_test.js`: the C API linked with the library and run under Node against a mock `navigator.usb` (`cmake --build build/em --target run_test_webusb`; `make test` runs it when `make` was run before) |
| `tests/test_serial_worker.js` | The real `serial_worker.js` over the library: `pick`, `sopen`, `srx`, `swrite` / `swack`, `sstats`, `sclose`, `forget` (also the packed one) |
| `tests/test_workers.js`, `tests/worker_harness.js` | The real `usb_worker.js` and `can_core.wasm` in a Node `vm` against mock USB adapters (Elmue blobs and echoes, clock requests, PEAK records): `node tests/test_workers.js build/multi apps/dearfdcan_web` after `make MODE=multi`; with `build/tmp/single/usb_worker_bundle.js` as a third argument the packed worker of the single-file build |

`make test` builds and runs the native tests with CTest (in `build/native`) and, when `build/multi` exists, the worker tests. The direction
of the project (libraries for transport and CAN, and the utility) and the decisions taken are in `DECISIONS.md`.

Build tooling in the repository root:

| File | Role |
|---|---|
| `CMakeLists.txt`, `libs/*/CMakeLists.txt`, `apps/dearfdcan_web/CMakeLists.txt`, `tests/CMakeLists.txt` | The description of the build (libraries, the Emscripten page and worker module, the native tests) |
| `Makefile` | Front-end for it with the commands above (`make`, `MODE=multi`, `test`, `serve`, `clean`) |
| `emsdk-exec.sh` | Sets up the Emscripten environment and runs a command (edit the SDK path for your machine) |
| `apps/dearfdcan_web/pack_worker.py` | Packs the workers for the single-file build |

Tunables: `RX_SLOTS`, `TX_INFLIGHT`, `PUBLISH_MS`, `BATCH_CREDITS` at the top of `apps/dearfdcan_web/usb_worker.js`; table/trace limits at the top of `libs/can-engine/can_core.cpp`.

## Measured transmit throughput

Benchmark window, CAN FD + BRS, 8 data bytes, 11 bit ID, CANable 2.5 (Elmue firmware, G0B1 = dev 1, G431 = dev 2), a PCAN-USB FD as receiver, receive windows
closed, 10 s runs, 60 fps page, all three adapters BUS ON. The bit rates allow 19.3 kframes/s (51.8 us a frame, no stuff bits). "Received" is what the receiver counted.

| Sender | Mode | Offered | Received | Lost | Notes |
|---|---|---|---|---|---|
| G0B1 | as fast as possible (echo paced), window 75 / 150 / 200 | - | 3.0 / 5.0-5.3 / 6.0 kframes/s | 0-42 | rate follows the window: the page feeds the sender once per frame |
| PCAN-USB FD | as fast as possible, window 150 | - | 5.0 kframes/s | 0-1293 | one frame per USB transfer, the same rate: the limit is the page |
| G0B1 | fixed rate | 7000 | 6.7 kframes/s | 4 % | |
| G0B1 | fixed rate | 10000 / 15000 | 7.0 / 7.2 kframes/s | 30 % / 52 % | the adapter saturates at about 7-8 kframes/s |
| G431 | fixed rate | 7000 | 7.0 kframes/s | 0.8 % | |
| G431 | fixed rate | 10000 / 15000 | 9.1 / 11.9 kframes/s | 9 % / 21 % | up to 13.2 kframes/s with 32 FIFO slots |
| G431, 64 bytes, 29 bit ID, no BRS | as fast as possible | - | 1.6 kframes/s | 0 | 95 % of what the bit rates allow: the bus is the limit |
| G431, 64 bytes, BRS | as fast as possible | - | 4.6 kframes/s | 0 | 85 % of what the bit rates allow |

"Find the maximum" (2026-11-13, worker markers): G431 to G431 (WeAct Studio v2, Elmue firmware 0x261001), 1M / 4M, 8 data bytes FD + BRS, 3 s runs, at most
0.1 % lost: **11.2 kframes/s with 64 FIFO slots, 8.5 with 32, 5.4 with 16** (58 % of the bit rates' 19.3 kframes/s with 64). The adapter's FIFO was never
full, one TX blob is in flight at a time, and the blob carries at most the free slots: the rate is about slots / (time of one USB transfer and its echoes),
so a deeper FIFO, or more than one blob in flight, is what would raise it. Above the maximum the frames the adapter cannot take pile up in the worker's queue
and are dropped. Echoes missing: up to 43 in 33 k frames. 64 data bytes, echo paced (window 150): 3.3 kframes/s, 61 % of the bit rates' maximum, nothing lost.

Second pair (2026-11-14, the other G431 board as sender, same settings), "find the maximum" with all variants:

| Variant | Without losses | Above it |
|---|---|---|
| tx echoes, 64 / 32 / 16 FIFO slots | **15.9** / 13.8 / 8.0 kframes/s (82 % of the bit rates' maximum with 64) | the losses are the frames the worker's queue dropped: the adapter lost none |
| without tx echoes, 64 / 32 / 16 slots | 4.6 / 7.2 / 7.3 kframes/s | losses with nothing dropped: the adapter drops whole blobs that do not fit its FIFO (no back pressure), the more slots a blob may hold the sooner |
| echo paced, window 50 / 100 / 150 / 200 | 2.4 / 4.4 / 5.9 / 7.3 kframes/s | rate = window x about 36 per second: the page's loop |

Without echoes the worker cannot know how full the FIFO is, so this mode shows whether the firmware holds the host back (NAK on the OUT endpoint)
instead of dropping: with such a firmware it should reach the rates of the echo mode. Echoes missing: up to 129 in about 48 k frames near the maximum.

Firmware with a transmit ring (2026-11-14, `4dd3b53-dirty`, 8192 bytes ring, both G431 WeAct Studio v2, same settings, 3 s runs):

| Variant | Without losses | Above it |
|---|---|---|
| tx echoes, whole ring / 64 / 32 frames | **16.4** / 11.8 / 9.1 kframes/s (85 % of the bit rates' maximum with the ring) | lost = dropped by the worker's queue: the adapters lost none |
| without tx echoes, whole ring / 64 / 32 frames | 15.6 / 16.1 / 15.9 kframes/s | 0.1-0.5 % lost with nothing dropped above about 15.8 kframes/s: lost between the sender and the receiver |
| echo paced, window 50 / 100 / 150 / 200 | 2.3 / 4.3 / 5.5 / 7.1 kframes/s | rate = window / the page's round trip (about 28 ms) |

Without echoes the NAK of the ring firmware replaces the dropped blobs of the older firmware (4.6-7.3 kframes/s with losses before). With echoes
the rate is about frames per transfer / time of one transfer (one blob in flight): 13.4 / 1.6 ms = 8.4k with 32, 25 / 2.2 ms = 11.5k with 64,
65 / 4.0 ms = 16.3k with the ring. A transfer took about the bus time of its frames plus 0.4 ms, although the ring was never full from the host's view.
Echoes missing: up to 77 in about 50 k frames near the maximum.

What the runs showed:

- Above the saturation rate the adapters refuse transfers ("transmit stalled", "adapter TX buffer full" in the event log); the worker sends a refused
  transfer again up to 3 times, then the frames are given up. The number of FIFO slots the worker fills (64, 32, 16) changed the rate by 10 % at most and did not
  stop the "TX buffer full" reports, so the overflow is not the 64-slot FIFO alone.
- Under load the adapters drop tx echoes although the frames are on the bus (459 / 4891 / 11597 of 70 / 100 / 150 k frames for the G431 at 7 / 10 / 15 kframes/s).
  The report therefore counts "lost" from the receiver and shows "echoes missing" apart.
- The as-fast-as-possible mode is limited by the page (window x about 30 per second), the fixed rate by the adapter.

## Known limitations

- Chromium only. An adapter is matched by VID/PID/serial. Identical adapters without serial numbers can be told apart only by
  "not yet in use", so after replugging them their device numbers may be swapped.
- Only CAN channel 0 of an adapter is used; multi-channel adapters (gs_usb with several channels, PCAN-USB X6 / Pro FD with two ports) show their
  channel count but are driven as one channel.
- PEAK specifics: the protocol is picked from the USB ids only (no manual override); every transmitted frame requests a TX echo, there is no
  hardware loopback switch and the CAN clock is fixed at 80 MHz. The calibration records are used for the drift / spread statistics only: PEAK's
  own driver notes that their clock is not guaranteed to share a base with the frame timestamps (the PCAN-USB X6 for one), so the frame times keep
  using the lowest-latency estimate, now following the measured drift instead of a fixed allowance. Cache-critical records and the remaining
  fields of the error codes are not decoded; error type "counter decremented" updates the counters only.
- SLCAN specifics: the protocol cannot be detected from the serial port, so every port added with **Add Serial Port** is SLCAN (dialect detected or
  chosen); a serial port without USB ids is told apart from another one only by its position in the browser's list of permitted ports. There are no
  hardware timestamps (arrival times of the serial chunks, spread inside a chunk) and no TX echo (frames you send do not show up in the trace); a
  classic Lawicel adapter has only the nine standard bit rates (`S0`..`S8`), no FD and no loopback; an error reply to a transmitted frame is only
  counted (TX errors). Whether `SerialPort` objects can be transferred to the serial worker depends on the browser: if not, the worker finds the
  port again with `getPorts()`; whether Web Serial is usable inside the dedicated worker depends on the browser version too.
- At most 8 adapters (`kMaxDevices` in `can_protocol.h`, `MAX_DEVICES` in `usb_worker.js`, `MAX_DEVICES` in `webusb_bridge.cpp`). The limits
  of the ID table (65536 rows) and the trace are shared by all adapters.
- `TX_INFLIGHT = 4` keeps several bulk OUT transfers in flight; WebUSB does not guarantee their order. Set it to `1` if strict frame order matters.
- Elmue protocol specifics: frames are sent one per USB transfer (the adapter can take blobs of several transmit frames, this program does not
  batch them); the bridge filters for multi-channel boards are not exposed; the adapter's flash, pin and error-state requests are not used. The
  receive buffer of gs_usb adapters is 2048 bytes (the size of the largest blob).
- The adapter→page clock mapping is an estimate. gs_usb adapters with timestamps: a line through the clock samples (see Features; needs three
  good samples, until then and for the other protocols: lowest observed latency, 100 ppm drift allowance). Legacy candleLight firmware latches
  the timestamp for this request only at USB start-of-frame (up to 1 ms old), so its spread is larger; the Elmue firmware reads the clock at
  once. Cycle times use the raw adapter timestamps and are exact.
  Without hardware timestamps cycle times fall back to arrival times and show USB/browser jitter.
- The ID table holds at most 65536 IDs, the page keeps 2000 trace rows.
- The page wasm has Emscripten's default fixed 16 MB heap (no `ALLOW_MEMORY_GROWTH`); the ID table costs roughly 250 bytes per ID.
- There is no automated test suite in the repository yet.

## Change history

See [ChangeLog.md](ChangeLog.md).

## License

Apache License 2.0, see `LICENSE`.
