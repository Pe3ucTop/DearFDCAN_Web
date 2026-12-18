# Change log

What the code looked like before the rework and what was actually changed, written from the code itself
(the git history was created afterwards and does not follow these steps). Entries are in the order the work was done.

**Before (2026-10-20, starting point).** The page owned the USB device. Reception was a single `transferIn` that
was re-issued only after the previous one completed, so between two requests no receive buffer was posted. Every transfer
cost a `malloc`/`free`, a copy, a `std::function` call and a `std::vector` allocation, and only the first frame
of a transfer was parsed. Frame times were taken on the main thread in the callback, i.e. after rendering
delays. Starting and stopping the channel quickly could leave two receive chains running; any receive error
stopped reception for good; control requests were fired without waiting for each other and the channel was shown
as open before the adapter had acknowledged the mode request; TX had no backpressure and every frame used echo id 0; a
cable unplug was not detected.

**2026-10-20, USB pump and races** (`usb_worker.js`, `webusb_bridge.*`, `app_ui.cpp`)
- 6 concurrent `transferIn` slots, each re-armed first thing in its completion handler.
- Generation token instead of a start/stop flag: stale completions are ignored; the pump lives for the whole connection (WebUSB cannot cancel a pending transfer), "bus off/on" only gates processing.
- Recovery after repeated errors by `releaseInterface`/`claimInterface`; `clearHalt` on STALL; watchdog that probes the control pipe (a silent bus is not a failure); `disconnect` event handling.
- Control requests run in a strict queue with a 2 s timeout each and an acknowledgement; the channel opens only after the `MODE_START` ack, and a failed start sequence is rolled back (a rejected `HOST_FORMAT` is tolerated).
- Bounded TX queue (4096) with at most 4 transfers in flight; unique `echo_id` per frame.
- A transfer holding several equally sized frames is split into frames when the stride is unambiguous.

**2026-10-20, Worker.** All USB I/O moved from the page into a dedicated Worker (WebUSB is available there, `requestDevice()`
stays on the page). Page and worker exchange `postMessage` with transferred buffers and credit-based flow control; no shared memory.

**2026-10-20, CAN core in the worker** (`can_core.cpp`, `can_wire.h`). A second wasm module inside the worker parses frames,
keeps the ID table and the trace queue and publishes snapshots, so the page handles about 60 small updates per second regardless of
bus load. `CanMessage` became plain data (`CanPayload` = fixed 64-byte array instead of `std::vector`) so frames and table rows
move between the two wasm modules with `memcpy`. "Reset Table"/"Clear Trace" commands are acknowledged by sequence number so
stale snapshots cannot resurrect cleared rows.

**2026-10-20, hardware timestamps.** The adapter's `HW_TIMESTAMP` mode flag is now enabled when the adapter reports the
feature (before, no timestamp was ever requested). Cycle time per ID is the difference of 32-bit adapter timestamps (wrap-safe).
Trace times come from a mapping of the adapter clock onto the page clock.

**2026-10-20, single-file build.** `-sSINGLE_FILE` for the page and the core, plus `pack_worker.py` and a Blob-URL worker, so one
`index.html` is enough (confirmed working with WebUSB on real hardware). `compile_script.sh` got `single`/`multi` modes, `set -e`,
a fixed ImGui include path (`./$IMGUI_DIR` with an absolute directory pointed to a non-existent folder) and no longer relies on `source`
under `/bin/sh` (dash); builds go through `emsdk-exec.sh`.

**2026-10-23, URL parameters.** `baudrate`, `sample_point`, `data_baudrate`, `data_sample_point` (`url_params.h`, `AppUI::ApplyUrlParameters`).

**2026-10-27, repository cleanup.** Build outputs are ignored, the unused `CAN_ERR_FLAG` constant and the commented-out SDL/pthread
experiments in the build script were removed, `compile_script.sh` usage text matches its name, the README was written.

**2026-10-27, build layout.** Sources, headers and the worker moved to `src_inc/`. The build logic moved from the shell script into a
`Makefile`: results go to `build/<mode>/`, compiled objects are cached in `build/obj` (Dear ImGui is compiled once; a change recompiles only the
affected files, tracked through generated dependency files), `compile_script.sh` is a wrapper. The page is now compiled and linked with `-O2`
(it used no optimization flags before); the single-file `index.html` shrank from about 1.7 MB to 0.87 MB. In the environment it was built in the
`-O2` page could only be checked statically (the optimized JS parses, the Blob-worker start, the snapshot call and the URL reader are present, every identifier
used by the `EM_JS` bodies is still defined); it was then confirmed working on hardware.

**2026-10-27, several adapters.** Before, the whole stack assumed one adapter: one `USBDevice` and one set of receive/TX/control queues in the
worker, one connection and channel state and one bit-timing configuration in the UI, no device number in a frame, a table row per CAN ID.
- *Worker:* `usb_worker.js` was restructured around a `Device` class; there is one context per device number (0..7) with its own `USBDevice`,
  receive slots (generation token), control queue, bounded TX queue, watchdog, recovery and statistics. All messages carry `dev` (and `epoch`
  for the messages that belong to a connection). Opening is serialized across adapters and never hands out a `USBDevice` that another context
  already holds, which lets identical adapters without serial number coexist. An unplug event is matched by object identity first. The bulk
  endpoints and the receive size are now read from the interface descriptor (defaults 1/2/512 when it is not available) and reported to the page.
  The publish timer and the watchdog run while any adapter is open.
- *Core and formats:* frames are tagged with the device number (`CanMessage::dev`, staging records carry it), the ID table key became
  (device, extended flag, ID), the clock mapping is kept per adapter (`core_reset_clock(dev)`), and the snapshot header carries per-device
  frame counters (80 bytes now).
- *Bridge:* the JS side keeps a table of slots (picked `USBDevice` + connection state + epoch). New calls: connect / disconnect / remove per slot;
  every command takes the device number. New events: device added (what the browser knows: name, manufacturer, serial, USB and device revision),
  opened (with the endpoints), closed (with the reason) and a user-facing notice (no free slot, adapter already connected). Statistics are per device.
- *UI:* the connection window and the adapter information were merged into one window with a device list and an information pane (the adapter
  description is read from the adapter with `GS_USB_BREQ_DEVICE_CONFIG` in addition to `BT_CONST`). Bit timing, mode and CAN clock are per adapter;
  the channel start/stop sequence, its acknowledgements and the roll-back on failure are per adapter. The tables got a `Dev` column
  (receive table, trace, periodic jobs, history) and the receive views a device filter. Transmit has a target selector; jobs and history remember
  their target, jobs of a removed adapter are disabled instead of being silently retargeted.
- *Verified:* the worker with three scenarios of mock adapters (independent open, identical adapters without serial, simultaneous reception with the real core,
  per-device rx gate, control isolation with a hung adapter, TX routing and endpoints, unplug, reconnect with a new epoch, recovery and watchdog of one adapter,
  stray commands), also on the packed single-file worker; the core and the bridge's event/statistics handling natively (ASan/UBSan); the UI logic
  (adapter events, per-device channel sequences and acks, send to one/all, history/jobs targets, snapshots with two rows per ID, removal) headless with the real Dear ImGui,
  and its layout by rendering the ImGui draw lists to an image. Not verified: operation with real, simultaneously connected adapters, and the
  JS code of the bridge (chooser, slot table, reconnect) in a real browser: it was only checked statically (it parses and its identifiers are defined).

**2026-10-27, protocol layer split (stage 1 of adding a second protocol).** `can_protocol.h/.cpp` held both the protocol independent types
and everything gs_usb specific. They were split into `can_protocol_common.h` (types, bit-timing and DLC helpers) and `can_protocol_gsusb.h/.cpp`
(gs_usb requests, structures, frame parsing/building), following the structure of the proposal in `to_merge/`, but based on the current code
(that proposal predates the `CanPayload`/`dev` types and the multi-frame parser). `can_protocol.h` stays the entry point: `CanProtocolHandler`
keeps its API and forwards to the gs_usb backend, so the UI and the core did not change; `GsDeviceBittiming` is an alias of the generic
`CanBittiming` (same 20-byte layout). Behaviour is unchanged, checked by running the old and the new implementation on the same inputs
(about 400 000 random and malformed receive transfers, 200 000 frames to build, all bit-timing and DLC cases) and comparing digests: identical.
One defect was fixed on the way: a frame announcing more data than it holds (for example a 24-byte transfer with the FD flag and DLC 15, or such
a frame inside a multi-frame transfer) made the parser read up to 64 bytes beyond the frame (AddressSanitizer: heap-buffer-overflow). The parser
now copies what is there and pads the payload with zeros; frames that are well formed are not affected.

**2026-10-27, PEAK PCAN-USB FD protocol (stage 2).** The adapter family is selected by the USB ids (`CanDetectProtocol` in C++,
`detectProtocol` in the worker). New `can_protocol_pcan.*` contains the uCAN structures, taken from PEAK's own Linux driver sources
(`pcanfd_usb_fw.h`, `pcanfd_usb.c`, `pcanfd_core_user.h` of peak-linux-driver 9.3.1), not from the draft in `to_merge/`: 28-byte receive and
20-byte transmit records, command opcodes, option bits, frame flags, timing register widths, 64-row acceptance filter, command transfers of at
most 512 bytes (terminated by eight 0xFF bytes unless full). Because a record can be split between two USB transfers, the core keeps a receive-stream
state per adapter (`CanRxStreamState`, reset on open, when the receive gate is toggled and on recovery). The worker performs the open handshake
(vendor requests "driver loaded" and "firmware info" with recipient *other*), takes the endpoint numbers from the firmware info, sends command
transfers in order (`cmd_out`, acknowledged with the command id) and probes liveness with the firmware-info read. The UI starts a PEAK channel by
writing the command transfers (clock, options, nominal and data timing, filter, bus on) and treats the channel as open when the last one was
written; bit timing is calculated from the fixed 80 MHz clock within PEAK's limits (`CanBitTimingLimits`). gs_usb behaviour is unchanged (digests
of about 400 000 receive transfers and all timing/DLC cases are identical to the pre-stage-2 code). Verified without hardware: structure sizes and
field offsets against the PEAK headers, command byte streams, record parsing including fragmentation and a fuzzer under ASan/UBSan (one defect found
and fixed there: a negative `memcpy` size on an inconsistent stream state), the core with a PEAK adapter next to a gs_usb one, the worker against
mock `USBDevice`s (handshake, endpoints from the info record, command order and failure ack, fragmented stream, stream reset, handshake failure,
liveness probe), also with the packed single-file worker, the UI sequences (start/stop/rollback, TX bytes, timing limits) headless, and both build
modes without warnings. **Not verified: any real PEAK adapter.** Timestamps are treated as microseconds as in PEAK's driver. Adapters with
several CAN ports are a later stage.

**2026-10-27, GitHub Pages.** `make` (single mode) also copies the page to `docs/index.html` (plus `docs/.nojekyll`), the folder GitHub Pages serves.

**2026-10-28, SLCAN over Web Serial, a serial worker and `emscripten_webserial`.** New protocol `can_protocol_slcan.*`, following the
CANable 2.5 firmware sources (`Firmware/Slcan/control.c`, `buffer.c`, `settings.h`) rather than the draft in `external_resources/Emscripten_WebSerial_ext`,
whose parser used the wrong frame letters for CAN FD (`r`/`R` instead of `d D b B`), folded lower case into upper case (so every standard ID looked
extended) and invented flag characters. Frame lines are `t T r R d D b B` with an optional `S` (ESI) suffix; commands are answered by `\r` / BEL, or
`#\r` / `#<code>\r` in feedback mode (`MF`), and `V` answers a line with the clock and the bit-timing limits that the UI uses for the exact timing
commands `s<brp>,<seg1>,<seg2>,<sjw>` and `y...`; the start sequence is `C`, `MF`, `MS`, `s`, `y`, `O`/`OS`/`OI`. Lawicel adapters get `S<code>` and `O`/`L`.
The core keeps a line reassembly state per adapter (the stream state grew to 256 bytes: the `V` line can be 199 characters), reports non-frame
lines as reply tokens, can gate frames per adapter and spreads the frame times of a serial chunk over the interval since the previous chunk. Serial I/O
is a separate worker (`serial_worker.js`), connected to the CAN worker by a `MessageChannel` (decision: the CAN worker stays asymmetric, it keeps the USB
path and hosts the core, so USB transfers take no extra hop; a benchmark under Node put one hop at roughly 6-12 µs of CPU per transfer and about
0.2 ms of latency, which would have been acceptable but buys no speed). The UI got **Add Serial Port**, baud rate, dialect choice and a bit-rate list
for classic adapters. `emscripten_webserial/` is a separate reusable library that exposes Web Serial ports as `/dev/ttyWebN` device nodes (found while
reading the Emscripten sources: `FS.registerDevice`, a `poll` stream op, and `stream.tty` for termios). Verified without hardware: parser and
builder against a port of the firmware's formatter, chunking at every offset, a fuzzer under ASan/UBSan, the core, the UI sequences (probe, both start
sequences, rejected command, FD refused on a classic adapter, stop) headless, a screenshot of the Devices window, the workers against mock
`SerialPort`s on Web Streams with an adapter simulator (open, `V`, start sequence, error replies, chunked reception, gate, TX, reply timeout, unplug,
reopen, `getPorts()` fallback, two dialects) also with the packed single-file workers, and the library against a mock `navigator.serial`.
**Not verified: any real SLCAN adapter, Web Serial inside a worker in a real browser, transferability of `SerialPort`, and the library in a browser.**

**2026-10-29, ElmueSoft CANable 2.5 extensions of gs_usb and clock synchronisation.** Checked the gs_usb layer against the firmware's
`candlelight_def.h`: the program spoke only the legacy protocol. New `can_protocol_elmue.*`: the compact bulk messages (`kHeader` size+type; rx
frame 7 bytes + data, tx frame 8 bytes + data, with/without the 4 byte timestamp), blobs (`frame_count` + `MSG_RxBlob`, up to 2048 bytes), tx
echoes by marker, error reports, bus load and text messages, plus the control requests `BT_CONST_EXT` (separate limits of the data phase, which the
timing calculation now respects), board info, host filters, bus load report, termination and the feedback read (`GET_LAST_ERROR`). The extended
requests only work while the last `MODE` request carried `ELM_DevFlagProtocolElmue`, so the open sequence and every stop send a mode reset with
the flag, and the start sequence is: host format, reset, bit timing(s), filters, bus load, termination, start (flags Elmue + USB blobs + timestamps),
each required step followed by a feedback read because the firmware cannot stall the data stage to report a rejected parameter (the UI then stops
the channel and says what was rejected). Control OUT transfers can now be tagged with an id (acknowledged as that id), since `MODE` is sent twice.
In the core `PROTOCOL_GS_USB_ELMUE` is selected per channel start; the worker stages every transmit message so the core can turn a tx echo (marker
only) back into the sent frame; error reports become frames (`is_error`, own table rows, decoded in the trace) and bus load / text / error lines
go to the page as events, which show up in the device pane (bus state, error counters, bus load, last error). UI: Elmue protocol and HW
timestamps switches, bus load report, termination switch, up to eight hardware ID filters, board information. gs_usb receive transfers are now
2048 bytes for every gs_usb adapter (no re-claim when an Elmue channel starts). Not implemented: transmit blobs (they need flow control from the
echo markers), bridge filters of multi-channel boards, flash / pin requests.
Clock synchronisation: while a gs_usb channel runs with hardware timestamps the worker reads `GS_USB_BREQ_TIMESTAMP` (a burst of 8 requests
after the start, then one per second) and measures each round trip; the core keeps the last 64 samples (offset = page time in the middle of the
request minus adapter time), keeps the ones with the shortest round trips, fits a line (offset and drift, slope limited to 500 ppm, fitted only over
at least 4 s) and reports the drift, the rms spread and the worst deviation of the used samples; with three good samples the frame times follow the
line (never later than the moment the frame was handled), before that the old latency minimum is used. The Devices window shows the numbers. A
timestamp slightly older than the newest one seen (a frame behind a clock sample) is jitter now, not an adapter restart. Verified without hardware:
parser, builder, blobs, echoes and a fuzzer under ASan/UBSan (10 712 checks), the core with stage records, echoes and events, the clock fit against
a simulated clock with 80 ppm drift, noisy and sometimes long round trips and a 32 bit wrap (drift estimated 82 ppm, spread 0.26 ms, frame times
within 0.07 ms), the worker against a mock Elmue `USBDevice` (2048 byte transfers, tx staging, blob with echo / bus load / error / frame, events,
sync burst and stop, switch back to legacy), the UI sequences headless with real Dear ImGui (open, capabilities, Elmue start with filters,
feedback rejection, failed required / optional transfers, legacy start byte for byte as before, TX bytes, events, rendering) and both build modes
without warnings. **Not verified: any real CANable 2.5 or other Elmue adapter.**

**2026-10-29, PEAK error, status, bus load and calibration records.** The PEAK parser skipped every record that is not a CAN frame (the start
sequence even switched the bus load report off). Now it decodes `ERROR` (type, direction, error counters), `STATUS` (passive / warning / bus off /
recovered), `BUSLOAD` (4096 = 100 %), `CALIBRATION` and `OVERRUN` (layouts from `pcanfd_core_user.h`, `pcanfd_usb_fw.h`). Errors and status changes
become frames in the Elmue error layout (`is_error`), so the trace and the device pane decode them with the same code, and leave as event lines
(`U` load, `E` error, `S` state, `T` text); the start sequence enables the error and bus load options and the calibration records
(`PCAN_USB_OPTION_CALIBRATION` through the USB option mask, as PEAK's driver does), the stop sequence clears them. The calibration records are the
only clock information PEAK sends (there is no timestamp request): the core pairs each with the arrival time of its transfer and fits a line to the
samples whose delay is lowest after taking out the drift, giving drift and spread. They are **not** used to place frames: PEAK's driver says their
clock does not always share a base with the event timestamps, and the two use separate 64 bit extensions here, so a different base cannot reset the
frame mapping. The frame mapping (lowest latency) follows the measured drift instead of the fixed 100 ppm allowance once it is known. Verified without
hardware: record decoding, split records, a fuzzer (ASan/UBSan), start / stop option bytes, a simulated clock 60 ppm slow with delayed records and a
32 bit wrap (estimated 62 ppm, spread 0.09 ms), the worker with a mock PEAK `USBDevice` (events, sync messages, no timestamp request) and the UI.
**Not verified: any real PEAK adapter** (the error / status / bus load record layouts and the option bits come from PEAK's driver sources only).

**2026-10-30, step 0 of the split into libraries and a utility** (`DECISIONS.md`): no behaviour change, the protocol logic moved to where it
belongs. `AppUI` held the start / stop sequences, the matching of acknowledgements, the capability queries, the bit-timing limits and the
choice of the transmit format of every protocol; it is now `can_adapter.*`: a driver per protocol (`GsUsbAdapter` with the Elmue mode,
`PcanAdapter`, `SlcanAdapter`) over an `ITransport` interface (control out / in, command out, start / stop of the receive pump) that the page
implements with the bridge (`BridgeTransport`), reporting to an `IAdapterListener`. The driver works on two plain structures that the slot
inherits, `AdapterState` (what the adapter and the channel are) and `ChannelConfig` (what the user wants), so the windows still show and edit
the same fields. The UI keeps rendering, the settings and the forwarding of events. `usb_worker.js`: `Device` is the part common to every USB
adapter, `GsUsbDevice` (Elmue staging of the transmitted frames, clock requests) and `PcanDevice` (firmware handshake, calibration statistics)
the protocol classes, chosen from the USB ids when the slot is opened. The headless tests that had lived only in a scratch directory are in the
repository now (`tests/`): the sequences of all three protocols through `AppUI` (98 checks, unchanged by the move: they were run on the code
before it and after it) and the real worker against mock adapters (20 checks). Both build modes without warnings.

**2026-10-30, step 1 of the split: libraries, CMake, native tests.** `src_inc/` is gone: `libs/can-core` (types), `libs/can-protocols` (gs_usb,
Elmue, PEAK, SLCAN and the facade), `libs/can-engine` (the worker core, `can_wire.h`), `libs/can-adapters` (the drivers), `libs/emscripten-webserial`
(unchanged, moved) and `apps/dearfdcan_web` (the monitor with its two workers and `pack_worker.py`); no source line changed in the move, the include
paths come from the CMake targets. CMake is the description of the build; the `Makefile` keeps its commands (`make`, `MODE=multi`, `serve`, `clean`,
new `test`) and calls it, `compile_script.sh` is removed (it only wrapped `make`). One configuration (`build/em`) holds both modes as targets
`single` and `multi`, so the objects, Dear ImGui among them, are compiled once; the results are still in `build/single/` and `build/multi/` and the
single-file page is still copied to `docs/`. `can-engine` is an object library, so the module and the tests link its objects directly. The native
configuration builds the libraries and `tests/`, run by CTest under ASan / UBSan: `test_elmue` (messages, blobs, echoes, a fuzzer, the core with
transmit records), `test_clock_sync` (the clock fit against a simulated clock), `test_pcan_records` (PEAK records, options, calibration statistics) and
`test_app_ui` (the adapter drivers through the interface; it builds `app_ui.cpp` natively against stand-ins for `<emscripten.h>` and `<GLFW/glfw3.h>`).
The first three are the tests that had been lost with the scratch directory. Checked on a copy after the move: 4 native tests, 20 worker checks,
both Emscripten modes without warnings, `docs/index.html` published. The move is `tools/restructure.sh` (`git mv`), to be run once.

**2026-10-30, step 2 of the split: the JavaScript transport libraries.** The transport half of `usb_worker.js` and the whole logic of
`serial_worker.js` moved into two libraries that know nothing of CAN, WebAssembly or `postMessage`. `libs/webusb-io/webusb_io.js`: `UsbPort`
(finding the permitted device that no other port holds, with an open lock; the open sequence with a handshake callback; `rxSlots` pending
transfers with generations; recovery; ordered `controlTransfer` / `commandTransfer` with timeouts that never reject; the transmit queue with
transfers in flight; the watchdog; loss) with hooks for the owner. `libs/webserial-io/webserial_io.js`: `SerialConnection` and
`findPermittedPort` (open with DTR/RTS and a timeout, the read loop that survives recoverable stream errors, ordered writes with acknowledgements,
close during open) with a hooks object. In `usb_worker.js` the classes are now `Device extends UsbPort` (the page's messages, the link to the
core) with `GsUsbDevice` and `PcanDevice` on top; `serial_worker.js` is a shell that maps the link messages to a `SerialConnection`. The libraries
are loaded with `importScripts` in the multi-file build and packed in front of the workers in the single-file build (`pack_worker.py` takes
`--usb-lib` / `--serial-lib`); `build/multi/` has two more files. The messages between the page and the workers are specified in
`apps/dearfdcan_web/WORKER_PROTOCOL.md`. Tests (all under Node, in CTest): `test_webusb_io` (47 checks: matching of identical adapters opened
at once, hook order, slot re-arming, stall / babble, recovery and stale generations, loss, ordered control transfers, timeouts, the transmit
queue and in-flight limit, the watchdog), `test_webserial_io` (31), `test_serial_worker` (9, also the packed worker); `test_workers` (20) passes
unchanged against the refactored worker, multi-file and packed. Found by the tests, not changed: a failing write errors the whole Web Streams
sink, so a serial port cannot write again until it is reopened (reading is not affected). Behaviour is otherwise as before; both Emscripten modes
build without warnings.

**2026-10-30, step 3 of the split: `libs/emscripten-webusb`.** WebUSB for any program compiled with Emscripten. `webusb.h` is a C API
modelled on WebUSB, not on libusb (decision of `DECISIONS.md`): up to 8 devices by index; `webusb_request_device` (chooser with filters) and
`webusb_scan` (permitted devices, also in a worker); `webusb_open` (configuration + interface); descriptor information (ids, class, BCD versions,
strings, endpoints); `webusb_control_out` / `_in` and `webusb_bulk_out` with completion callbacks (id, status, user pointer, the bytes of an IN);
`webusb_start_receive` with a callback per completed transfer (time stamped, several transfers always pending); events for added / opened /
closed / error / cancelled / scan done; counters. `library_webusb.js` is only the C face (table, callbacks, marshalling between the heap and the
transfers); the transport is `webusb_io.js`, linked as `--pre-js`. To make that possible `UsbPort` got: a device object given by the caller
(`openDevice({device, configuration})`), receiving on demand (`autoReceive: false`, `beginRx`, `stopRx`) and completion callbacks of transmits
(`enqueueTx(data, ep, done)`, `done(false)` for what never ran). The monitor's behaviour does not change (its tests pass as before; `test_webusb_io`
grew to 57 checks). Test: `libs/emscripten-webusb/test` links a C program with the library for Node and drives it against a mock `navigator.usb`
(scan, chooser filters, open and failed open, endpoint lists, control transfers in order with data copied at the call, bulk OUT with a full queue,
receive with a 20 kB transfer and stop, unplug and reopen, close during open); CMake target `run_test_webusb`, run by `make test`. **Not
verified: a real browser or a real device.**

**2026-10-30, lost device after start, event log** (`webusb_io.js`, `usb_worker.js`, `webusb_bridge.*`, `app_ui.*`). On real hardware a device was
reported lost ("device 1 lost, worker 2 disconnect") shortly after use and the log was gone. Likely cause (a hypothesis: there was no log to
confirm it): while the port recovers from receive errors it releases and re-claims the interface, and a transfer issued in that window fails
with `InvalidStateError`, which was taken for an unplug. Now transfers wait for the recovery (`waitRecovery`), the TX pump does not run during
it, gone-errors in that window do not declare the device lost, and a failed recovery is reported as such. New regression test in
`test_webusb_io` (65 checks; fails against the old behaviour). The transport's warnings and errors now travel to the page (`log` message,
rate limited) and, with connections, BUS ON/OFF and losses with their reasons, go to a persistent **Event log** window. Not verified on hardware.

**2026-10-30, Elmue TX blobs and transmit FIFO accounting** (`webusb_io.js`, `usb_worker.js`, `can_core.cpp`, `can_adapter.*`, bridge). Taken from the
"100% bus load" demo of the ElmueSoft firmware. Before, every frame was its own USB transfer and nothing stopped the host from overrunning the
adapter's 64-slot transmit FIFO. Now `UsbPort` has a `planTx` hook (hold the queue or merge the first items into one transfer); in Elmue mode the
worker counts the frames on the wire (the core's `core_tx_pending`: staged and not yet echoed, minus the ones still queued), sends no more than the
free slots, and, when the adapter has `ELM_FEATURE_USB_BLOBS` (new `kRxFlagTxBlobs` / `blobs` field of `rx`), sends the queued frames as one TX
blob of up to 2048 bytes. Echoes that stay away for 1 s are given up (`core_tx_forget`, warning in the event log) so the queue cannot block for good.
Tests: 4 checks of `planTx` in `test_webusb_io` (69), a mock-adapter test in `test_workers` (29 checks: merge, order, blob format, the FIFO limit,
release by echoes, stall, no blobs without the flag). **Not measured on hardware; the throughput gain is not quantified yet.**

**2026-10-30, Benchmark window** (`benchmark.*`, `app_ui.*`). View menu "7. Benchmark": the transmit stress test of the ElmueSoft demo, with a result. The
sender hands out frames with a 32 bit sequence number; in the default mode it keeps at most N (default 150, max 200: the marker space is 255) frames
waiting for their echo, so the worker's transmit blobs and FIFO accounting are what limits the rate; a fixed rate is possible too (and needed for an
adapter without echoes: without any echo one second after the start the run is aborted). The counters are the exact ones of the Receive Table: the
sender's echoes and the receiver's frames for the test ID; every run uses new IDs (`first ID + 16 * run + sender`), so they start at zero. Result:
sent / echoed / received / lost, frames per second, payload kbit/s, the share of what the bit rates allow (bus time of a frame computed from the field
lengths, without stuff bits), computed bus load against the one the adapter reports, longest gap at the receiver, transmit errors; the summary goes to
the Event log. Tests: `test_benchmark` (136 checks: bus time, pacing, window, fixed rate, no-echo abort, evaluation) and a run through `AppUI` in
`test_app_ui`. **Not run on hardware; the figures of a real run are the point of the window and are not known yet.**

**2026-10-30, clipboard** (`libs/browser-clipboard`, `clipboard.*`, `main.cpp`, `app_ui.*`). Emscripten's GLFW 3.2.1 (`-sUSE_GLFW=3`) has stubs for
`glfwSetClipboardString` / `glfwGetClipboardString`, so until now every copy was lost: the Copy buttons of the Event log and the Benchmark and Ctrl+C / Ctrl+V
in text fields did nothing. Now `BrowserClipboard::Install()` (after the ImGui backend) replaces ImGui's clipboard functions. `browser_clipboard.js`
(linked as `--pre-js`): paste = the text of the last `paste` event; copy = `navigator.clipboard.writeText`, then `execCommand('copy')`, and if both are
refused the text waits and is written by the next click / key press or handed to the next `copy` event (the newest write wins; focus is restored
after the fallback). The Copy buttons show "Copied" or "The browser refused: click again or press Ctrl+C". Compared with the header
`emscripten-browser-clipboard` (checked in `to_merge/`): no stale text on Ctrl+C (its `copy` handler answers before ImGui has set the new text), a
fallback and a visible result instead of an ignored promise, no start-up text, no `ccall`. Tests: 23 checks against a mock browser, `test_app_ui`.
**Not tried in a real browser (Chrome, Firefox, Safari differ in how long after a click they allow `writeText`).**

**2026-10-30, Benchmark diagnostics** (after the first runs on hardware: 2.3 kframes/s with 64 bytes, 4 kframes/s with 8 bytes, 2.1 kframes/s with the
Receive Table and Trace open). The report now shows how often the page fed the sender, the window use, frames that never reached the bus, how long
the adapter's FIFO gate held the queue back, and USB transfers with the frames in each (worker statistics `txGateMs`, `txXfers`, `txFrames`, bridge
`UsbDeviceStats`); the drain time is 1.2 s so that one statistics message lands after the run. Failed transmit transfers are logged with their status
and size (`webusb_io.js`). Tests: `test_benchmark`, `test_webusb_io`, `test_workers` (31 checks).

**2026-10-30, TX batching, stall retry** (`webusb_io.js`, `usb_worker.js`, `app_ui.*`; after the second round of hardware runs: 4.6 kframes/s with 8 bytes,
FIFO gate closed 3 % of the time, 15457 USB transfers carrying 3.0 frames each, about one "transmit stalled" a second). The rate was limited by the number
of USB transfers (about 1500 a second, four in flight at 2.6 ms each), not by the bus or the FIFO: with TX blobs the worker now keeps one transfer in flight
(`TX_BLOB_INFLIGHT`), so the frames that queue up meanwhile go out together in the next blob. A transfer the adapter stalls is sent again after 2 ms,
up to 3 times, at the same place in the queue (`txStallRetries`), before its frames are given up (statistics `txRetries`). The adapter's own error
reports (for example "TX buffer overflow") go to the Event log, one line a second per adapter. Tests: `test_webusb_io` (73), `test_app_ui`.
**Not run on hardware.** Cause of the stalls is not known (the firmware drops what does not fit into its FIFO without a stall).

**2026-10-30, Benchmark: lost frames and missing echoes** (`benchmark.*`, `app_ui.*`; hardware runs showed frames that reached the receiver without an echo from
the sender, which the report counted as "never on the bus"). With a receiver, "lost" is now the frames that never arrived (sent, or echoed if more, minus
received) and "echoes missing" the frames the receiver got without an echo; the rate is what the receiver counted (else the echoes, else the sent frames).
Without a receiver the old "sent without an echo" stays. While a run is shown the window gives the average rate over the time of the sending (the time stands still
during the drain, so the figure matches the report) and, next to it, the rate of the last second. Also measured: the "as fast as possible" rate follows the
window (75 / 150 / 200 -> 3.0 / 5.0 / 6.0 kframes/s), i.e. it is limited by how often the page feeds the sender, for every adapter (PCAN with one frame per
transfer reached the same 5 kframes/s); the fixed rate does not depend on the echoes. Tests: `test_benchmark` (lost / echoes missing, elapsed time).

**2026-10-30, Benchmark: pacing by the receiver, FIFO slots** (`benchmark.*`, `app_ui.*`, `usb_worker.js`, `webusb_bridge.*`; fixed-rate runs on hardware: the
G0B1 sender takes about 7 kframes/s of 8-byte FD+BRS frames and drops the rest, the G431 about 12 kframes/s and more; echoes go missing under load: 459 / 4891 / 11597
of 70 / 100 / 150 k frames at 7 / 10 / 15 kframes/s, although the frames arrive, which clogged the window of the as-fast-as-possible mode). With a receiver chosen, the
window is now freed by the larger of the echo count and the receiver's count. New field "Adapter FIFO slots to fill" (1..64, default 64): message `tx_fifo` to the worker
(`GsUsbDevice.txFifo` replaces the constant in the FIFO gate); it is set at the start of a run and set back to 64 at its end; the report says "N of 64 slots used". It is meant
to find out whether the losses above 7 kframes/s come from the adapter dropping blobs that do not fit its FIFO. Tests: `test_benchmark`, `test_app_ui`, `test_workers` (32).
**Not run on hardware.**

**2026-10-30, big tables: ListClipper, no repeated sorting** (`app_ui.*`; with the Receive Table and the Trace open the page ran at about 15 frames/s and the
Benchmark was fed 15 times a second). Both tables built every row every frame (the trace up to 2000 rows x 7 cells with a formatted string per row); no
`ImGuiListClipper` was used. Now both build only the rows in view (`id_table_rows_built_`, `trace_rows_built_` count them for the test). The sort of a view runs
only when the view is not in order already (`SortUnlessSorted`: one pass over a growing sequence); the trace needs no sort for time ascending and is reversed for
time descending. Measured throughput of the Benchmark was added to the README ("Measured transmit throughput"). Test: `test_app_ui` (`TestTableViews`).
**The frame rate with the windows open was not measured.**

**2026-11-13, CAN FD data phase: smallest prescaler** (`can_protocol_common.h`, `can_protocol.*`, `can_adapter.*`, `app_ui.*`; on hardware the Benchmark got no
echo at all with the default bit rates 500k / 2M, but worked with 1M / 4M from the URL). The automatic timing searched for about 16 quanta, which at 160 MHz and
2 Mbit/s gives a data prescaler of 5; the CANable firmware switches transmitter delay compensation on from about 2 Mbit/s (`can.c`: SSP offset below 64 clocks) whatever the prescaler, and TDC works only
with a data prescaler of 1 or 2 (ISO 11898-1, 11.3.3), so no frame with BRS could be sent (4 Mbit/s happened to get prescaler 2). The data phase now takes the
smallest prescaler that gives the exact rate within the limits (2 Mbit/s at 160 MHz: brp 2, 40 quanta); the nominal phase is unchanged. A gs_usb adapter that does
not report its data limits gets those of the STM32 FDCAN (32 / 16 / 16 / 32) instead of the wide nominal ones. The Benchmark report now has a line for the sender
and the receiver: device, MCU and board, firmware version, both bit rates with sample point, prescaler and quanta. Tests: `test_app_ui` (timings for 40...160 MHz).
**Not run on hardware.**

**2026-11-13, Benchmark: find the maximum; Elmue markers and lost echoes** (`benchmark.*`, `app_ui.*`, `usb_worker.js`, `can_core.cpp`, `can_protocol_elmue.*`,
`can_adapter.cpp`). For checking firmware changes:
- "Find the maximum" (`BenchSweep`): fixed-rate runs (3 s by default) from 1000 frames/s growing by 30 % while the loss stays within the limit (0.1 %), then four
  halvings between the last rate that passed and the first that failed; at most what the bit rates allow. Optionally once each for 64, 32 and 16 FIFO slots. The
  window shows every run and the result per slot count; "Copy result" adds the table.
- Marker space: the Elmue markers (1..255) were counted by one counter for all adapters, and the worker staged every queued frame under its marker, with up to
  4096 frames queued: under overload a new frame took the marker of one still waiting, whose echo was then lost ("echoes missing" partly came from this). Every
  adapter now has its own counter, and the queue of an Elmue adapter holds at most 176 frames (176 + 64 in the FIFO < 255); more is dropped and counted.
- Lost echoes: the core numbers the staged frames; when the FIFO looks full for 100 ms although later frames were echoed, the frames sent before the last echoed one
  are given up (`core_tx_forget_stale`, `stats.txEchoLost`) instead of waiting 1 s for all (the 1005 ms gaps seen on the G0B1). Echoes that never come at all (no bus
  partner) still take the 1 s path.
- The bit timing editor warns when a data prescaler above 2 is set by hand at a rate where the CANable firmware uses delay compensation.
Tests: `test_benchmark` (sweep against a model adapter), `test_app_ui` (a sweep step), `test_workers` (lost echoes, queue cap; 37). **Not run on hardware.**

**2026-11-13, Benchmark: reused IDs** (`app_ui.cpp`, `benchmark.*`; a sweep of 18 runs gave "received 74726 of 71550 sent", "longest gap 168077 ms" and rates above
the offered one). The runs took their IDs from 16 values only and assumed the table rows of an ID start at zero; after 16 runs the rows of an earlier run were
counted again. The runs now step through the ID space above the first ID in steps of 8 (about 95 runs for 11 bit IDs from 0x500), and the counts the rows of the
run's IDs already have are taken as the base; a reused receiver row reports its longest gap as not known. Test: `test_app_ui` (wrapped IDs). The sweep and the
max-mode result of that session are not valid.

**2026-11-13, Elmue markers given by the worker** (`usb_worker.js`; after the fix of the IDs: a 3553 frames/s run lost 42 frames and the worker dropped 42). The
queue limit of 176 frames (above) dropped the bursts the page sends after a slow frame (up to 100 ms of frames at once, 480 at 4800 frames/s), so the sweep
measured the queue, not the adapter. The worker now writes the marker into the message when it sends it (`stampTx`, in `planTx`) and stages the frame for the core
only then: only the frames on the wire (at most the FIFO) hold a marker, the queue is 4096 again, and a frame sent again after a stall keeps its marker. The core's
pending count is now the frames on the wire directly. Tests: `test_workers` (the worker's markers, a 400 frame burst drops nothing; 39).
Hardware result after it (G431 to G431, 1M / 4M, 8 bytes): 11.2 / 8.5 / 5.4 kframes/s without losses with 64 / 32 / 16 FIFO slots (README). The sweep table
now has a "dropped" column (frames the worker's queue dropped: the page offered more than the adapter took).

**2026-11-14, Benchmark without tx echoes; window series** (`benchmark.*`, `app_ui.*`, `usb_worker.js`, `webusb_bridge.*`). The firmware sends no echo for
marker 0 (`can.c`), so a run can go without echoes when a receiver counts the frames: message `tx_fifo` got `noEcho` (the worker writes marker 0, stages nothing,
does not count the FIFO; a blob is at most the slots), `WebUsbBridge::SetTxMode` replaces `SetTxFifoSlots`. A single run has the checkbox "Without tx echoes"
(refused without a receiver or for a sender not in the Elmue protocol); "Find the maximum" can repeat every FIFO variant without echoes and then make one
echo-paced run per window (50, 100, 150, 200). The sweep table has a "mode" column (echo, no echo, w <window>). Without echoes the report has no "echoes
missing" / "sent without an echo". Tests: `test_benchmark` (variants and windows), `test_app_ui` (refusals, the worker told, reset), `test_workers` (marker 0,
blob size; 41). **Not run on hardware.**

**2026-11-14, echo-paced window freed by sequence numbers** (`benchmark.*`, `app_ui.cpp`; a run without echoes reached 3.1 kframes/s with 98 of 150 frames
"waiting" on average). The window counted sent minus done frames, so every lost frame (rejected by the adapter, dropped, echo missing) kept its place for the
rest of the run. The test frames carry a sequence number and the frames of one ID reach the bus in order, so the newest sequence number in the sender's echo row
or the receiver's row now marks everything before it as done (`BenchCounters::echo_seq / rx_seq`, `TxBenchmark::Due(now, counters)`); a row reused from an
earlier run counts only once a frame of this run arrived. Test: `test_benchmark` (`TestWindowBySequence`).

## Verified overall

The CAN core, frame parser and URL parsing were unit-tested natively (ASan/UBSan) and the worker was exercised against mock devices with the
real core module in Node; the single-file Blob-Worker and the `-O2` page were confirmed on hardware with one adapter. Throughput numbers and the
accuracy of hardware timestamps were not measured.

**2026-11-14, CANable firmware with a transmit ring** (`can_protocol_elmue.*`, `can_adapter.*`, `can_core.cpp`, `usb_worker.js`, `webusb_io.js`, `benchmark.*`, `app_ui.*`)
- Board info is read with 60 bytes: a firmware with a transmit ring adds `TxQueueBytes` (56 bytes = the older firmware, a queue of 64 frames). It goes to the worker with the `rx` message (`txQueueBytes`) and is shown in the adapter info and the benchmark report.
- The worker's transmit window counts bytes for such a firmware: 8 + the data rounded up to 4 per frame (`ElmTxQueueCost`, `core_tx_pending_bytes`), up to `TxQueueBytes − 72`, and at most 250 frames waiting for an echo (the marker space). The older firmware keeps the window of 64 frames.
- TX blobs are at most 255 frames and 2047 bytes; without echoes a blob is no longer limited to 64 frames on a ring firmware (its NAK paces the transfers).
- `tx_fifo slots` is a frame limit on top of the adapter's queue, 0 = no limit (the default, and what the benchmark restores at the end).
- The time the transmit transfers take until the adapter accepts them (a full ring answers NAK) is measured (`stats.txOutMs`, `txOutMaxMs`) and reported by the benchmark as average / longest transfer, not as an error.
- Benchmark: "frames on the adapter at most" (0 = its queue) replaces "FIFO slots"; the sweep compares the whole ring with 64 and 32 frames (older firmware: the queue with 32 and 16); the report says how many frames of the run's size the queue holds.

**2026-11-15, benchmark: keep the worker's queue full** (`usb_worker.js`, `webusb_bridge.*`, `benchmark.*`, `app_ui.*`)
- The worker posts its transmit counters (`txq`: frames taken onto the wire, frames dropped) with every display frame when they changed; the page keeps them in `UsbDeviceStats::tx_taken` / `tx_queue_dropped`.
- New pacing of "as fast as possible" (the default): the page keeps `queue_fill` frames (default 1000, at most 3000) waiting in the worker's queue, so the worker's gate (ring, echoes) and the adapter's NAK set the rate, not the page's round trip of about 28 ms. The rate counts what had arrived when the time was over (the queue drains afterwards). The window of echoes stays as the other choice.
- "Find the maximum" can end with such a run, and one without echoes when that variant is chosen (`SweepConfig::fill`, mode "fill" / "fill ne" in the table).

**2026-11-15, several TX blobs in flight** (`usb_worker.js`, `webusb_bridge.*`, `benchmark.*`, `app_ui.*`)
- `tx_fifo` takes `inflight` (1..4, 0 = 1): how many TX blob transfers the worker has on the way at once. With one, the next blob leaves only after the browser reported the previous one done, and a late report (36 ms gaps on the bus with the queue full) leaves the adapter without frames; with more the next blob already waits at the USB host. The room on the adapter counts the frames of every blob on the way (their markers are given when the blob is built), and bulk OUT keeps the order. A changed mode pumps the queue at once.
- Benchmark: "USB transfers in flight" (back to 1 after the run, shown in the report); "find the maximum" ends with queue-full runs with 1, 2 and 3 transfers in flight (mode "fill x2" ...), also without echoes when that variant is chosen.

**2026-11-20, CANable firmware 0x261119, legacy error frames, blocks** (`can_protocol_gsusb.cpp`, `can_protocol_elmue.*`, `can_core.cpp`, `can_adapter.cpp`, `usb_worker.js`, `app_ui.*`, `tests/`, `Makefile`, `BLOCKS.md`)
- Legacy gs_usb: an error frame (`CAN_ERR_FLAG` 0x20000000 in the ID) was shown as a data frame with an 11 bit ID. It is now the adapter's error report (`is_error`, error classes in the ID, 8 detail bytes), never an echo, and the core makes an event line of it as for the Elmue protocol: bus state, error counters and the event log work for legacy adapters too. Firmware 0x261119 of the CANable 2.5 reports a transmit frame it discards (Tx timeout, bus off, CAN FD in a classic channel) this way in the legacy protocol and no longer sends a fake echo for it.
- The legacy echo is the "fake echo" of the candleLight firmware: sent when the adapter stored the frame, not when it was on the bus. The benchmark says so in the report for a legacy sender (and recommends a receiver).
- An Elmue adapter with firmware older than 0x261119 and without a transmit ring gets a notice recommending the update (`ELM_FIRMWARE_RECOMMENDED`).
- The benchmark window's result table and lines no longer speak of FIFO slots (frames on the adapter, "all").
- `BLOCKS.md`: the four blocks (WebUSB, WebSerial, CAN device drivers, GUI) with files, interfaces, tests and open items; the tests have CTest labels and `make test BLOCK=webusb|webserial|drivers|gui` runs one block.

**2026-11-20, multi-channel adapters** (`can_protocol_common.h`, `can_protocol_gsusb.*`, `can_core.cpp`, `can_adapter.*`, `webusb_io.js`, `usb_worker.js`, `webusb_bridge.*`, `app_ui.*`, `tests/`)
- Every CAN channel of a gs_usb adapter is a device slot of its own (`kMaxChannels` = 4). When `DEVICE_CONFIG` of channel 0 reports `icount` > 0, the page opens the further channels (`WebUsbBridge::OpenChannel`, JS `js_webusb_open_channel`: the slot the channel had before or a free one); they are labelled "ch N", closed with channel 0 and removed with it, and take the protocol choice (Elmue or legacy) of the adapter.
- The driver addresses its channel: `wValue` of every request and, in the legacy protocol, the channel byte of the frames (`AdapterState::channel`).
- Worker: a further channel is a `GsUsbDevice` on the `USBDevice` of channel 0 (`openDevice({device, shared: true})` of `webusb-io`, new: claims only its own interface, closing releases it). In the Elmue protocol it uses its own interface (CANable 2.5: 0, 2, 3) and endpoints; in the legacy protocol it sends through channel 0's OUT endpoint, and channel 0's receive transfers carry its frames, which are staged while any channel of the adapter runs.
- Core: the legacy gs_usb parser reports the frame's channel byte; `core_set_channel_slot(dev, channel, slot)` maps it to the slot of the channel, frames of a channel without a slot or with a closed gate are dropped, error frames become event lines of their channel's slot. The worker now sets the core's gate for USB slots too.
- Tests: the routing in the core (`test_elmue`), both kinds of further channels in the real worker (`test_workers.js`: own interface and endpoints in Elmue, channel byte in legacy, closing with channel 0), the slots, requests and removal in the UI (`test_app_ui`).

**2026-11-20, device numbers like a USB hub** (`app_ui.*`, `can_adapter.*`, `usb_worker.js`, `webusb_bridge.cpp`, `tests/test_app_ui.cpp`)
- The user sees adapter numbers, not slots: an adapter gets the smallest number no other adapter has when it is added (`DeviceSlot::dev_no`), its channels share it and are shown as `N.C` (`DevName`); a single-channel adapter stays `N`. Used everywhere a device is named: labels and device combos, the Dev columns of the receive table, the trace, the periodic jobs and the history (sorted by adapter, then channel: `DevOrder`), the event log, notices (`IAdapterListener::OnNotice(dev, text)`), window titles and the benchmark report. A removed adapter's rows keep its name.
- Devices window: one row per adapter with the USB / serial description, the connection and Connect / Disconnect / Remove, then one row per channel (`N.C`) with its CAN state and Start / Stop. The information pane shows the adapter's description (adapter, serial, VID:PID, USB, firmware, clock, channels, features, board) once, from its first channel, and then the selected channel (state, endpoints, transfers, errors, TX queue, protocol mode, bus, clock sync).
- The messages of the bridge and the worker no longer name slot numbers.

**2026-12-15, CANable firmware 0x261213** (`can_protocol_elmue.*`, `can_protocol_gsusb.cpp`, `can_adapter.*`, `usb_worker.js`, `app_ui.*`, `tests/`)
- Protocol constants of the firmware: requests 24..28 (pins, flash, time sync proposal), `ELM_BREQ_LAST` = 31 (29..31 reserved), `MKB_BREQ_RECOVER_BUS_OFF` = 32; mode flags `ELM_FEATURE_STREAM_USB` (bit 17, unused) and `MKB_FEATURE_MANUAL_RECOVER` (bit 18); the legacy-only error classes; `ElmPinStatus`, `ElmPinOp`, `ElmPinId(port, pin)` (0x10..0x7F) and `BuildPinStatus` for the GPIO pins of developer boards (no user interface yet).
- Legacy error frames: the firmware sets 0x200 as SocketCAN's `CAN_ERR_CNT` (error counters valid), not as a CRC error any more; the parser drops the classes that only repeat the data bytes (0x004, 0x008, 0x010, 0x200), so the ID has the Elmue meaning. A legacy report of firmware before 0x261213 shows no CRC error.
- Bus off recovery: the firmware leaves bus off by itself after 100 ms and reports "controller restarted" (0x100), the bus state becomes active. The channel option "Auto bus off recovery" (adapters with `MKB_FEATURE_MANUAL_RECOVER`, default on) starts the channel with the manual flag when it is off; a "Recover" button sends the request while the channel is bus off. Without the feature a bus off gets a notice that the channel must be restarted.
- The firmware drops the frames waiting in its transmit queue at the recovery without echoes: the worker frees the echo window at a bus off or restart report at once (counted as lost echoes) instead of after 1 s.
- Firmware 0x261213 stalls a control request whose data it rejects (bit timing, a start without a bit rate): in the Elmue start the feedback read after the stalled step names the reason ("the adapter rejected the bit timing: baud rate not set"); a legacy start that is stalled gets a notice.
- The bus state, error counters and last error are shown for legacy adapters too.

**2026-12-15, GUI split and workspace** (`app_ui.*`, `apps/dearfdcan_web/ui/`, `CMakeLists.txt`, `Makefile`, `tests/`)
- Dear ImGui is in `libs/imgui` (v1.93.0, a git submodule) instead of a path outside the project.
- `app_ui.cpp` (2700 lines) is split into one file per window in `apps/dearfdcan_web/ui/` (see BLOCKS.md); `app_ui.cpp` keeps the slots, the adapters' events, transmitting, the menu bar and the layout.
- The workspace has three windows: RX, RX statistics, TX history. They are placed once and then stay where the user puts them (View > "Tile ..." brings back the tiling with the browser window).
- The three windows (and the periodic jobs) share one table: Time, Dev, Dir, CAN ID, Type, DLC, Len, Count, Cycle, Data, Info, with the same sorting and context menu (use as template, copy data; send again / remove, pause / resume / send once for the TX rows).
- View > Time format: relative seconds, Unix epoch or local "yyyy-mm-dd hh:mm:ss.uuuuuu", all with microseconds.
- Devices menu: add a USB device, add a serial port (with its baud rate), start / stop all channels, the Devices window. The Devices window has only the table (also a right-click menu to add); a device's information and settings are in its own window ("Settings", or a click on the selected row).
- Sending: TX > Send message... opens the composer at the mouse; a click on the selected row of any table (or a double click, or "Use as template") opens it with that frame. "Send periodically" adds a periodic job to the TX history.

**2026-12-15, device table, Dev column, GPIO pins** (`apps/dearfdcan_web/ui/`, `app_ui.*`, `can_adapter.*`, `can_protocol_elmue.*`, `webusb_bridge.*`, `usb_worker.js`, `tests/`)
- The device table is fixed right under the menu bar, the width of the page and as high as its rows; the other windows are kept below it. Columns: number, adapter, serial, state, settings, actions. The settings are a table in the cell (protocol, nominal and data bit rate with sample point, FD, listen-only / loopback, HW timestamps, auto bus off recovery, termination): editable while the channel is stopped (a changed rate is calculated at once), text while it runs, with the bus state and load (and "Recover" for a manual recovery). The details stay in the device's window ("...").
- The Dev column of the frame tables and the device filters appear only once a second channel was started (`AppUI::UpdateDevColumn`: the slots whose channel was ever open; adding or connecting an adapter alone does not count), and then stay until the page is reloaded.
- GPIO pins (firmware 0x261213, Elmue protocol): a section of the device's window. Pins of ports A..G as output low / high or input (no pull, pull-down, pull-up), toggle, read once or every 0.5 s, remove; the adapter's verdict per pin (e.g. "invalid parameter" for the pins of CAN, LEDs, USB); the BOOT0 state and, after a confirmation, disabling it. Not offered for older firmware, other adapters, or while a channel of the adapter runs the legacy protocol (the firmware then refuses them).
- Driver: `CanAdapter::SetPin / ReadPin / PinsUnavailable`, `AdapterState::pins`. Every pin request is followed by `ELM_BREQ_GET_LAST_ERROR`; the requests carry ids (`0x1000 | step << 8 | pin`) so the answers need no queue.
- Transport: a control IN can carry an id like a control OUT (`ITransport::ControlIn(..., id)`, worker message `ctrl_in` with `id`); its answer carries the id, and a request with an id that fails (stall, timeout) is answered with no data instead of not at all.

