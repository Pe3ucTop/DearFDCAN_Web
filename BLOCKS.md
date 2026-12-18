# Blocks: the units of work

The project is worked on in four blocks. Each block has its own files, its own tests (`make test BLOCK=<name>`, or `ctest -L <name>`
in `build/native`) and talks to the others only through the interfaces listed here. A change inside a block that keeps these
interfaces needs no change elsewhere; a change of an interface is a change of both blocks and of the document that specifies it.
The layering and the reasons are in `DECISIONS.md`, what was done in `ChangeLog.md`.

```
 GUI       apps/dearfdcan_web (page): windows, benchmark, bridge to the worker
              │  ITransport (C++)          WORKER_PROTOCOL.md (postMessage)        can_wire.h (snapshots)
 DRIVERS   libs/can-core, can-protocols, can-engine, can-adapters; the device classes of usb_worker.js
              │  UsbPort hooks (JS)                       SerialConnection hooks (JS)
 WEBUSB    libs/webusb-io, libs/emscripten-webusb        WEBSERIAL  libs/webserial-io, libs/emscripten-webserial, serial_worker.js
```

## 1. WebUSB (`BLOCK=webusb`)

What it is: WebUSB access for any program, without CAN knowledge.

| | |
|---|---|
| Files | `libs/webusb-io/webusb_io.js` (`UsbPort`: matching, open, receive slots with generations, recovery, ordered control / command transfers, transmit queue with transfers in flight, watchdog, statistics), `libs/emscripten-webusb/` (`webusb.h` + `library_webusb.js`: a C API on top of it) |
| Offers | `UsbPort` and its hooks (`planTx`, `onRx…`, `finishTx`, …), its options (`txInflight`, `txQueueMax`, `rxSlots`, …) and the `st` counters (`txFrames`, `txDropped`, `txOutMs`, …); `webusb.h` |
| Uses | the browser's `navigator.usb` only |
| Contract | `libs/webusb-io/README.md`, `libs/emscripten-webusb/README.md` |
| Tests | `tests/test_webusb_io.js` (mock `USBDevice`), `libs/emscripten-webusb/test/` (C API under Node, needs `make` first) |

Open items:
- A transfer that is retried after a STALL is put back at the head of the queue; with more than one transfer in flight (`txInflight` > 1, now
  possible for TX blobs) a later transfer may already have completed, so the order on the wire changes. Hold the later ones back while a
  retry is pending, or give up instead of retrying when more than one is in flight.
- `transferOut` has no timeout: an adapter that NAKs forever (a full ring and no bus) keeps the transfer and the queue waiting until the
  watchdog or a close; report a transfer that waits longer than N seconds.

## 2. WebSerial (`BLOCK=webserial`)

What it is: Web Serial access for any program, without CAN knowledge.

| | |
|---|---|
| Files | `libs/webserial-io/webserial_io.js` (`SerialConnection`: open with DTR/RTS, read loop, ordered writes with acknowledgements), `apps/dearfdcan_web/serial_worker.js` (the shell the monitor runs it in), `libs/emscripten-webserial/` (ports as `/dev/ttyWebN`, stand-alone) |
| Offers | `SerialConnection` and its hooks object; the messages of the serial worker (`pick`, `sopen`, `srx`, `swrite` / `swack`, `sstats`, `sclose`, `forget`, in `WORKER_PROTOCOL.md`); the POSIX device nodes |
| Uses | the browser's `navigator.serial` only |
| Contract | `libs/webserial-io/README.md`, `libs/emscripten-webserial/README.md`, the serial part of `apps/dearfdcan_web/WORKER_PROTOCOL.md` |
| Tests | `tests/test_webserial_io.js`, `tests/test_serial_worker.js` (the packed one needs `make` first) |

Open items:
- The test of `libs/emscripten-webserial` (`test/test_webserial.c` + `run_test.js`) is run by hand (its README); give it a CMake target like
  `run_test_webusb` so that `make test BLOCK=webserial` runs it.

## 3. CAN / CAN FD device drivers (`BLOCK=drivers`)

What it is: everything that knows an adapter's protocol (gs_usb legacy, the ElmueSoft extension of the CANable 2.5, PEAK PCAN-USB FD, SLCAN),
and the core that turns the received bytes into frames, echoes, events and the snapshots of the page.

| | |
|---|---|
| Files | `libs/can-core/can_protocol_common.h` (types, DLC, bit timing), `libs/can-protocols/` (parsers and builders per protocol), `libs/can-engine/` (`can_core.cpp`: the worker's wasm core with the echo table, ID table, trace, clock fit; `can_wire.h`), `libs/can-adapters/` (one driver per adapter on `ITransport`: capabilities, start / stop sequences, bit timing, bus reports), and in `apps/dearfdcan_web/usb_worker.js` the classes `GsUsbDevice` (Elmue transmit window by echoes and ring bytes, TX blobs, markers, clock requests), `PcanDevice`, `SerialDevice` |
| Offers | `CanAdapter` / `AdapterState` / `ChannelConfig` (to the GUI), the `core_*` exports of the core, the snapshot format `can_wire.h` |
| Uses | `ITransport` (implemented by the GUI's bridge), `UsbPort` hooks (WebUSB block), the bytes of the serial worker |
| Contract | `apps/dearfdcan_web/WORKER_PROTOCOL.md` (`open`, `rx`, `tx`, `tx_fifo`, `events`, `txq`, `stats`, …), `libs/can-adapters/can_adapter.h`, `libs/can-engine/can_wire.h`; the firmware side: `CANable-2.5-firmware-Slcan-and-Candlelight/HW_Test/*/HOST_CHANGES.md` |
| Tests | `tests/test_elmue.cpp` (also the legacy gs_usb error frames), `tests/test_clock_sync.cpp`, `tests/test_pcan_records.cpp`, `tests/test_workers.js` (the real worker and core against mock adapters, needs `make MODE=multi` / `make`) |

Open items:
- The device classes still live in `usb_worker.js` next to the worker's glue (page messages, staging, snapshots). Moving them to a file of their
  own (e.g. `libs/can-adapters/usb_devices.js`, packed like the transport) would let this block change them without touching the GUI's worker.
- Multi-channel adapters (every channel a slot; `open` with `parent` / `channel`, `core_set_channel_slot`): not yet run on hardware with
  2 or 3 channels; PEAK PCAN-USB Pro FD (2 ports) is not supported.
- The default number of TX blobs in flight is 1; choose the default after the hardware runs with 1 / 2 / 3 (benchmark "fill x1/x2/x3").
- The CANable 2.5 drops tx echoes under load (frames arrive, echo missing) and, without echoes near the bus limit, loses 0.1–0.5 %
  (README, "Measured transmit throughput"): firmware side, keep the host's accounting (`core_tx_forget_stale`) until it is fixed there.
- Elmue: `ELM_ReqGetTimeSync` (28, clock through the USB frame number) and the `StreamUsb` capability (0x20000, messages cut by transfer
  boundaries) are not used.
- Firmware 0x261213: the GPIO pins of developer boards (`ELM_BREQ_SET/GET_PIN_STATUS`, `BuildPinStatus`; SLCAN `*PinXn:0/1/U/D/N/?`) have no
  user interface; SLCAN bus off recovery (`MB` / `Mb`) is not offered. The worker's reaction to bus off / restart reports (freeing the echo
  window) has no test in `test_workers.js` yet.
- From `HW_Test/REPORT_DearFDCAN_Web.md` §4: preflight before a benchmark (firmware string, capabilities), internal loopback test on one adapter,
  the adapters' error reports in the benchmark report, checks of the timestamps (monotonic, echo vs. receiver, drift, 32 bit wrap).

## 4. FD CAN viewer / GUI (`BLOCK=gui`)

What it is: the Dear ImGui page: windows, per-adapter settings, URL parameters, the benchmark, and the bridge that connects the C++ side to the workers.

| | |
|---|---|
| Files | `apps/dearfdcan_web/app_ui.*` (`DeviceSlot`, snapshot ingestion, transmit logic, menu bar and layout), `apps/dearfdcan_web/ui/` (one file per window, see below), `benchmark.*` (benchmark and "find the maximum"), `webusb_bridge.*` (EM_JS link to the workers, `ITransport` implementation, statistics), `main.cpp`, `clipboard.*`, `url_params.h`, `libs/browser-clipboard/`, `CMakeLists.txt`, `pack_worker.py`, `docs/index.html` (published build) |
| Offers | the page |
| Uses | the drivers (`CanAdapter`, `CanProtocolHandler`), the worker messages, the snapshots |
| Contract | the README (features, URL parameters) |
| Tests | `tests/test_app_ui.cpp` (headless, real Dear ImGui, a recording stand-in for the bridge), `tests/test_benchmark.cpp`, `tests/test_browser_clipboard.js` |

Open items:

Parts of the GUI (`apps/dearfdcan_web/ui/`, listed in `ui/ui_sources.cmake`; every file implements methods of `AppUI`):

| File | What |
|---|---|
| `ui_common.*` | hex payloads, sorting helpers, device colours and states, `FormatFrameTime` (relative / epoch / local date and time, µs) |
| `frame_table.cpp` | the frame table of RX, RX statistics, TX history and the periodic jobs: the same columns (Time, Dev, Dir, CAN ID, Type, DLC, Len, Count, Cycle, Data, Info), sorting, clipping, selection; a click on the selected row opens the composer with that frame |
| `rx_trace_window.cpp` | workspace window "RX" (every frame in order) |
| `rx_stats_window.cpp` | workspace window "RX statistics" (one row per adapter and ID) |
| `tx_history_window.cpp` | workspace window "TX history" (sent frames, periodic jobs) |
| `tx_composer_window.cpp` | the composer: a pop-up window at the mouse (TX > Send..., or a frame as the template) |
| `devices_window.cpp` | "add a device" menu, the device table under the menu bar (with a settings table in each row), the settings window of a device, filters, bit timing editors |
| `gpio_pins.cpp` | GPIO pins and BOOT0 of a CANable 2.5 (section of the settings window) |
| `log_window.cpp`, `benchmark_window.cpp` | event log, benchmark |
- Benchmark: "mode ladder" (classic 10 frames/s → classic max → FD → FD + BRS) and the adapters' error reports in the report (REPORT §4).

## Working on one block

- Read the block's contract documents first; keep its interfaces unless the task is to change them.
- Run `make test BLOCK=<name>`; before handing the work over, `make -j && make test` (all blocks).
- Record what changed in `ChangeLog.md` and, for an interface, in the document that specifies it.
