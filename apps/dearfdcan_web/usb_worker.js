'use strict';
// usb_worker.js - the CAN worker: USB adapters, serial adapters and CAN processing for several adapters, in a dedicated Worker.
//
// The page (Emscripten/wasm + ImGui) talks to this worker only through postMessage; there is no SharedArrayBuffer/Atomics. Ownership of
// every ArrayBuffer is handed over with the transfer list, so two contexts never touch the same bytes. The messages are specified in
// WORKER_PROTOCOL.md.
//
// Every adapter is a context addressed by its device number `dev` (0..MAX_DEVICES-1, chosen by the page). A context owns its transport
// (a UsbPort of webusb_io.js, libs/webusb-io: open, receive slots, control/TX queues, recovery, watchdog; or a serial port of
// serial_worker.js), so a hung or unplugged adapter never delays the others. The classes here add what is specific to the CAN adapters:
//   Device        the part every USB adapter has in common: the messages of the page, the link to the core
//   GsUsbDevice   gs_usb (candleLight / CANable): vendor control requests configure the adapter, one frame per bulk transfer (Elmue:
//                 several messages); while a channel runs with adapter timestamps the adapter clock is read once a second
//   PcanDevice    PEAK PCAN-USB FD (uCAN): commands are bulk OUT transfers to a command endpoint, frames and reports are records on a
//                 shared bulk IN endpoint (a record can span two transfers); the open handshake reads the firmware info
//   SerialDevice  SLCAN on a Web Serial port: stages the bytes the serial worker delivers and turns the core's reply tokens into command
//                 acknowledgements
// The protocol of a USB adapter is chosen from its USB ids, or forced by `protocol` of `open`.
//
// Received transfers of all adapters are copied straight into the staging buffer of one shared wasm module (can_core.js/.wasm, built from
// libs/can-engine) which parses the frames (tagged with the device number), keeps the "Table by ID" aggregates and the trace queue, and
// publishes compact snapshots of what changed. The page only applies snapshots; it never sees individual frames of a busy bus.

// The libraries and the core are loaded once per worker. In a multi-file deployment they are fetched with importScripts(); the single-file
// bundle made by pack_worker.py already contains them in front of this script. If the core fails to load, open requests are answered
// with 'closed'.
if (typeof WebUsbIo === 'undefined') importScripts('webusb_io.js');
const { UsbPort, withTimeout, errText, sameDevice, describeEndpoints, inspectEndpoints } = WebUsbIo;

const MAX_DEVICES = 8;              // must match kMaxDevices in can_protocol_common.h
const IFACE = 0;
const GS_RX_SIZE = 2048;            // gs_usb receive transfers: room for an Elmue blob (ELM_MAX_BLOB_SIZE in can_protocol_elmue.h)
const RX_SLOTS = 6;                 // concurrent transferIn requests kept pending per adapter
const TX_INFLIGHT = 4;              // concurrent transferOut per adapter; set to 1 for strictly serialized TX
const TX_QUEUE_MAX = 4096;
const TX_STALL_RETRIES = 3;         // a transfer the adapter stalls is sent again this many times before its frames are given up
const TX_BLOB_INFLIGHT = 1;         // with TX blobs one transfer at a time: frames queue up meanwhile and the next blob carries all of them
const TX_BLOB_INFLIGHT_MAX = 4;     // the page may allow more (message tx_fifo): the next blob already waits while the adapter takes one
const ELM_TX_FRAME = 10, ELM_TX_BLOB = 16;      // message types of the Elmue protocol (can_protocol_elmue.h)
const ELM_MAX_BLOB = 2047;                      // biggest transmit transfer the firmware takes
const ELM_TX_FIFO = 64;                         // transmit queue of a firmware without a ring (CAN_QUEUE_SIZE): 64 frames, more overflow it
const ELM_TX_RING_RESERVE = 72;                 // bytes of the transmit ring kept free: what a frame may lose at the end of the ring
const ELM_TX_FRAMES_MAX = 250;                  // frames waiting for an echo at most: their markers (1..255) must all differ
const ELM_TX_HEADER = 8;                        // bytes of an Elmue transmit message before the data
const ELM_TX_STALL_MS = 1000;                   // echoes that stay away this long are taken as lost, so the queue cannot stay blocked
const ELM_TX_LOST_MS = 100;                     // the FIFO looks full this long while later frames were echoed: the missing echoes are lost
const ELM_ERID_BUS_OFF = 0x40, ELM_ERID_RESTARTED = 0x100;   // error classes of an error report (can_protocol_elmue.h)
const ELM_MARKER_OFF = 7;                       // byte of the marker in an Elmue transmit message (1..255; the worker sets it when it sends)
const BATCH_CREDITS = 4;            // snapshots that may be unacknowledged by the page
const PUBLISH_MS = 16;              // snapshot period (about one display frame)
const STAGE_REC_HEADER = 12;        // u16 len | u8 dev | u8 ep_address | f64 host_time_ms
const CTRL_TIMEOUT_MS = 2000;
const WATCHDOG_MS = 1000;
const IDLE_PING_MS = 2000;          // RX silence after which an adapter is probed with a control IN
const PING_TIMEOUT_MS = 1500;
const PING_FAILS_MAX = 2;
const RX_ERRORS_BEFORE_RECOVER = 5;
const GS_USB_BREQ_BT_CONST = 4;     // harmless read used as liveness probe
const GS_USB_BREQ_TIMESTAMP = 6;    // the adapter's microsecond clock, read periodically to synchronise it with the page

// The USB transport of every adapter (see webusb_io.js); device matching skips the devices other contexts hold
const USB_OPTIONS = {
    iface: IFACE, rxSlots: RX_SLOTS, txInflight: TX_INFLIGHT, txQueueMax: TX_QUEUE_MAX, txStallRetries: TX_STALL_RETRIES, ctrlTimeoutMs: CTRL_TIMEOUT_MS,
    idlePingMs: IDLE_PING_MS, pingTimeoutMs: PING_TIMEOUT_MS, pingFailsMax: PING_FAILS_MAX, rxErrorsBeforeRecover: RX_ERRORS_BEFORE_RECOVER,
    tag: 'usb_worker', inUse: () => devices.filter(x => x && x.usb).map(x => x.usb)
};

// Clock synchronisation of gs_usb adapters: a burst of samples after the channel start for a quick first estimate, then
// one per second; the core fits a line (offset + drift) through the samples with the shortest round trips
const SYNC_FIRST_MS = 100;
const SYNC_BURST = 8;
const SYNC_BURST_MS = 150;
const SYNC_MS = 1000;
const SYNC_FAILS_MAX = 3;           // consecutive failures after which the adapter is not asked again

// Protocols (CanProtocolType in can_protocol_common.h)
const PROTO_GS = 0;
const PROTO_PCAN = 1;
const PROTO_SLCAN = 2;              // serial adapters (WebSerial), I/O is done by serial_worker.js

// SLCAN command acknowledgement: replies carry no id, they come in command order
const SLCAN_ID_VERSION = 0x56;      // the 'V' request, answered with a text line (SLCAN_CMD_VERSION in can_protocol_slcan.h)
const REPLY_TIMEOUT_MS = 1500;
let serialLink = null;              // MessagePort to serial_worker.js

// PEAK PCAN-USB FD (values from PEAK's Linux driver)
const PCAN_VID = 0x0C72;            // PIDs 0x0011 Pro FD, 0x0012 FD, 0x0013 Chip, 0x0014 X6
const PCAN_RX_SIZE = 2048;          // like the vendor driver: larger transfers split fewer records
const PCAN_EP_CMD_OUT = 1, PCAN_EP_CMD_IN = 1, PCAN_EP_MSG_IN = 2, PCAN_EP_MSG_OUT0 = 2;   // defaults, numbers without direction
const PCAN_VREQ_INFO = 0, PCAN_VREQ_FKT = 2;
const PCAN_VREQ_INFO_FIRMWARE = 1, PCAN_VREQ_FKT_DRIVER_LOADED = 5;
const PCAN_FWINFO_TYPE_EXT = 2;     // from this record type on the firmware info lists the endpoint numbers
const PCAN_FWINFO_SIZE = 84;

let mainOrigin = 0;
const devices = new Array(MAX_DEVICES).fill(null);

// CAN core (shared wasm module) and snapshot flow control
let core = null;
let stagePtr = 0, stageCap = 0, stageOff = 0, outPtr = 0, snapCap = 0;
let pubTimer = null;
let wdTimer = null;
let credits = BATCH_CREDITS;
let pool = [];
const stageHdr = new DataView(new ArrayBuffer(STAGE_REC_HEADER));
const stageHdrBytes = new Uint8Array(stageHdr.buffer);

// MODULARIZE'd Emscripten output defines the createCanCore factory
const coreReady = (async () => {
    if (typeof createCanCore === 'undefined') importScripts('can_core.js');
    const m = await createCanCore();
    core = m;
    stagePtr = m._core_stage_ptr();
    stageCap = m._core_stage_cap();
    outPtr = m._core_out_ptr();
    snapCap = m._core_out_cap();
})();
coreReady.catch(err => console.error('[usb_worker] cannot load can_core.js/.wasm:', err));

function now() {
    return performance.now() + performance.timeOrigin - mainOrigin;
}

// Same table as CanDetectProtocol() in can_protocol_common.h
function detectProtocol(vid, pid) {
    return (vid === PCAN_VID && pid >= 0x0011 && pid <= 0x0014) ? PROTO_PCAN : PROTO_GS;
}

// Firmware info record of a PCAN-USB FD adapter (layout of struct pcan_usbfd_fw_info; the fields after the
// first 28 bytes exist only in newer records, the record says how long it is)
// The interface of channel `ch` of a multi-channel gs_usb adapter: the ch-th vendor specific interface with a bulk IN and OUT endpoint
// (the CANable 2.5: interfaces 0, 2, 3; interface 1 is the firmware update). -1 if the adapter has fewer: its channels share interface 0.
function channelInterface(usb, ch) {
    try {
        const list = usb.configuration.interfaces.filter(i => {
            const a = i.alternate;
            return a && a.interfaceClass === 0xFF && a.endpoints.some(e => e.type === 'bulk' && e.direction === 'in') &&
                   a.endpoints.some(e => e.type === 'bulk' && e.direction === 'out');
        }).map(i => i.interfaceNumber).sort((a, b) => a - b);
        return ch < list.length ? list[ch] : -1;
    } catch (e) {
        return -1;
    }
}

function parsePcanFwInfo(dv) {
    const len = dv.byteLength;
    if (len < 28) return null;
    const u8 = (o) => dv.getUint8(o);
    const size = dv.getUint16(0, true);
    const fw = { size: size, type: dv.getUint16(2, true), hwType: u8(4), bl: [u8(5), u8(6), u8(7)], hwVersion: u8(8),
                 fwVersion: [u8(9), u8(10), u8(11)], devId: [dv.getUint32(12, true), dv.getUint32(16, true)],
                 serial: dv.getUint32(20, true), flags: dv.getUint32(24, true), endpoints: null, canCount: 0 };
    if (fw.type >= PCAN_FWINFO_TYPE_EXT && len >= 33 && size >= 33) {
        fw.endpoints = { cmdOut: u8(28) & 0x7F, cmdIn: u8(29) & 0x7F, msgOut: [u8(30) & 0x7F, u8(31) & 0x7F], msgIn: u8(32) & 0x7F };
    }
    if (len >= 34 && size >= 34) fw.canCount = u8(33);
    return fw;
}

// Open handshake of a PCAN-USB FD adapter: tell the module a driver is using it, read the firmware info
// and derive the endpoint layout. Both requests are best effort: without them the default layout is used.
async function pcanHandshake(usb) {
    const vendorOther = (request, value) => ({ requestType: 'vendor', recipient: 'other', request: request, value: value, index: 0 });
    try {
        await withTimeout(usb.controlTransferOut(vendorOther(PCAN_VREQ_FKT, PCAN_VREQ_FKT_DRIVER_LOADED), new Uint8Array([0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0])),
                          CTRL_TIMEOUT_MS, 'PCAN driver-loaded notification timeout');
    } catch (e) { console.warn('[usb_worker] PCAN driver-loaded notification failed:', errText(e)); }

    let fw = null;
    try {
        const r = await withTimeout(usb.controlTransferIn(vendorOther(PCAN_VREQ_INFO, PCAN_VREQ_INFO_FIRMWARE), PCAN_FWINFO_SIZE),
                                    CTRL_TIMEOUT_MS, 'PCAN firmware info timeout');
        if (r.status === 'ok' && r.data) fw = parsePcanFwInfo(r.data);
    } catch (e) { console.warn('[usb_worker] PCAN firmware info failed:', errText(e)); }

    const ep = fw && fw.endpoints;
    const layout = {
        cmdOut: ep ? ep.cmdOut : PCAN_EP_CMD_OUT, cmdIn: ep ? ep.cmdIn : PCAN_EP_CMD_IN,
        rxEp: ep ? ep.msgIn : PCAN_EP_MSG_IN, txEp: ep ? ep.msgOut[0] : PCAN_EP_MSG_OUT0
    };
    // "key=value;..." for the page
    let info = '';
    if (fw) {
        const ver = (a) => a[0] + '.' + a[1] + '.' + a[2];
        info = 'fw=' + ver(fw.fwVersion) + ';bl=' + ver(fw.bl) + ';hw=' + fw.hwVersion + ';mcu=' + fw.hwType + ';ser=' + fw.serial +
               ';ch=' + fw.canCount + ';fwtype=' + fw.type;
    }
    return { layout: layout, info: info };
}

// ---------------------------------------------------------------------------------------------
// One USB adapter: the transport is the UsbPort, this class connects it to the page and to the core
// ---------------------------------------------------------------------------------------------

class Device extends UsbPort {
    constructor(dev) {
        super('dev ' + dev, USB_OPTIONS);
        this.dev = dev;
        this.epoch = 0;
        this.rxEnabled = false;         // the page opened the gate: received frames are processed
        this.protocol = this.protocolId;
        this.syncTotal = 0;             // clock samples the core had when the statistics were last posted
        // Multi-channel adapters: every channel has a slot (and a Device) of its own. Channel 0 opens the USB device; a further channel
        // shares it (`parent` is the Device of channel 0, `channel` its number) and claims its own interface if the adapter has one.
        this.parent = null;
        this.channel = 0;
        this.children = [];             // channel 0: the Devices of the other channels, by channel number
    }

    // The other channels of this adapter that run in the legacy protocol: their frames come through this Device's receive transfers
    legacyChildActive() {
        return this.children.some(c => c && c.usb && c.rxEnabled && !c.elmue);
    }

    post(type, fields, transfer) {
        const msg = fields || {};
        msg.type = type;
        msg.dev = this.dev;
        msg.epoch = this.epoch;
        self.postMessage(msg, transfer || []);
    }

    get active() { return this.isOpen; }

    // -----------------------------------------------------------------------------------------
    // What a protocol class (GsUsbDevice, PcanDevice below) provides; the rest of this class is the same for every USB adapter
    // -----------------------------------------------------------------------------------------

    get protocolId() { return PROTO_GS; }                   // CanProtocolType
    async handshake(usb) { throw new Error('not implemented'); }   // -> { layout: {rxEp, txEp, cmdEp, rxSize}, info, text }
    onRxEnable(m) {}                // the receive gate opens (the page started a channel); the core is told the protocol here
    // Transfers in flight: with blobs one by default (the frames that queue up meanwhile go together in the next); more keep the next blob
    // waiting at the USB host, so a late completion does not leave the adapter without frames. The frames of every blob on the way are
    // counted as waiting for their echo (stampTx at planTx), so the room on the adapter is never given out twice. Bulk OUT keeps the order.
    applyInflight() {
        this.opt.txInflight = this.txBlobs ? (this.txBlobInflight || TX_BLOB_INFLIGHT) : TX_INFLIGHT;
    }

    onRxStarted(m) {}               // the gate is open and the adapter is connected
    onRxStopped() {}                // the gate closed
    onTeardown() {}                 // the session ends
    drainAux() {}                   // after the core processed a transfer: events and statistics that came with it
    // (probeRequest() and onTxQueued() are hooks of the UsbPort)

    // -----------------------------------------------------------------------------------------
    // Hooks of the UsbPort
    // -----------------------------------------------------------------------------------------

    onOpening() {
        core._core_set_protocol(this.dev, this.protocolId);                 // also starts a fresh receive stream
        core._core_set_rx_enabled(this.dev, 0);                             // nothing of this slot counts before its channel starts
    }
    onRecovered() { core._core_reset_stream(this.dev); }                     // the aborted transfers may have cut a record in two
    beforeTeardown() {
        publishTick();                                                      // hand over the last aggregates (of all adapters)
        // channel 0 goes: the other channels of the adapter go with it (they share its USB device)
        for (const c of this.children) if (c && c.usb) c.lost('the adapter (its channel 1) was closed');
    }
    afterTeardown() {
        this.rxEnabled = false;
        if (this.parent) {
            if (core) core._core_set_channel_slot(this.parent.dev, this.channel, -1);
            if (this.parent.children[this.channel] === this) this.parent.children[this.channel] = null;
        }
        this.onTeardown();
        updateTimers();
    }
    onLost(reason) { this.post('closed', { reason: reason }); }

    // The warnings and errors of the transport go to the page's event log (the console is gone when it was not open). At most a burst of
    // 10 lines and then 2 per second per adapter, so a failure that repeats cannot flood the page.
    onLog(level, text) {
        const t = performance.now();
        this.logBudget = Math.min(10, (this.logBudget === undefined ? 10 : this.logBudget) + (t - (this.logAt || t)) / 500);
        this.logAt = t;
        if (this.logBudget < 1) { this.logDropped = (this.logDropped || 0) + 1; return; }
        this.logBudget -= 1;
        const dropped = this.logDropped || 0;
        this.logDropped = 0;
        this.post('log', { level: level, text: dropped ? text + ' (' + dropped + ' lines before were left out)' : text });
    }

    // Copy one completed transfer into the core's staging buffer as [u16 len][u8 dev][u8 ep][f64 time][bytes]
    onRxData(dv) {
        if (!core || (!this.rxEnabled && !this.legacyChildActive())) return;
        stageBytes(this.dev, 0x80 | this.rxEp, new Uint8Array(dv.buffer, dv.byteOffset, dv.byteLength), now());
    }

    // Statistics of the clock samples for the page: [samples, good, offset ms, drift ppm, spread µs, min rtt ms, last rtt ms, worst µs, pushed]
    postSync() {
        const ptr = core._core_clock_stats(this.dev);
        const s = Array.from(new Float64Array(core.HEAPU8.buffer, ptr, 9));
        this.syncTotal = s[0];
        this.post('sync', { s: s });
    }

    // Event lines of the Elmue protocol ("U<percent>", "T<text>", "E<id>:<data>"): bus load, firmware text, error reports
    drainEvents() {
        const n = core._core_take_events(this.dev);
        if (n <= 0) return;
        const ptr = core._core_reply_ptr();
        const text = utf8.decode(core.HEAPU8.subarray(ptr, ptr + n));
        this.onEventText(text);
        this.post('events', { text: text });
    }
    onEventText() {}

    // -----------------------------------------------------------------------------------------
    // Open / close
    // -----------------------------------------------------------------------------------------

    async open(m) {
        if (this.usb) await this.close(null, true);
        this.epoch = m.epoch;

        try {
            await coreReady;
        } catch (err) {
            this.post('closed', { reason: 'CAN core module failed to load: ' + errText(err) });
            return;
        }

        // A further channel of a multi-channel adapter: it shares the USB device that channel 0 opened
        let criteria = { vid: m.vid, pid: m.pid, serial: m.serial };
        this.parent = null;
        this.channel = 0;
        this.opt.iface = IFACE;
        this.opt.autoReceive = true;
        if (Number.isInteger(m.parent) && m.channel > 0) {
            const p = devices[m.parent];
            if (!p || !p.usb || p.parent || p.constructor !== this.constructor) {
                this.post('closed', { reason: 'the adapter of this channel (its channel 1) is not connected' });
                return;
            }
            this.parent = p;
            this.channel = m.channel;
            this.opt.iface = channelInterface(p.usb, m.channel);           // -1: the channels share the interface of channel 0
            this.opt.autoReceive = false;                                   // started with the channel (see applyRxLayout)
            criteria = { device: p.usb, shared: true };
        }

        // The endpoint layout (and, for PEAK, the firmware info) depends on the protocol of this class
        let hs;
        try {
            hs = await this.openDevice(criteria, usb => this.handshake(usb));
            if (this.parent) {
                if (!this.parent.usb) throw new Error('channel 1 was closed meanwhile');
                this.parent.children[this.channel] = this;
                core._core_set_channel_slot(this.parent.dev, this.channel, this.dev);
            }
        } catch (err) {
            this.error('open failed:', err);
            this.post('closed', { reason: 'open failed: ' + errText(err) });
            return;
        }

        this.protocol = this.protocolId;
        this.st.rxPrev = this.st.rx;
        updateTimers();
        this.post('opened', { eps: hs.text, rxEp: hs.layout.rxEp, txEp: hs.layout.txEp, protocol: this.protocol, info: hs.info });
    }

    async close(reason, silent) {
        await this.closeDevice();
        if (!silent) this.post('closed', { reason: reason || '' });
    }

    // -----------------------------------------------------------------------------------------
    // Control and command transfers: executed strictly in order (the page's messages go through enqueue())
    // -----------------------------------------------------------------------------------------

    async control(m) {
        const isOut = m.type === 'ctrl_out';
        const ackId = m.id >= 0 ? m.id : m.request;     // the page may tag a control OUT with an id of its own
        if (!this.usb) {
            if (isOut) this.post('ctrl_ack', { request: ackId, ok: false });
            else if (m.id >= 0) this.post('ctrl_in', { request: ackId, data: new ArrayBuffer(0) });
            return;
        }
        const setup = {
            requestType: m.reqType || 'vendor', recipient: m.recipient || 'interface',
            request: m.request, value: m.value, index: m.index
        };
        const r = await this.controlTransfer(isOut, setup, isOut ? m.data : m.length);
        if (isOut) this.post('ctrl_ack', { request: ackId, ok: r.ok });
        else if (r.data) this.post('ctrl_in', { request: ackId, data: r.data }, [r.data]);
        else if (m.id >= 0) this.post('ctrl_in', { request: ackId, data: new ArrayBuffer(0) });   // a tagged request is answered even when it failed
    }

    // Bulk OUT command transfer (PCAN): same queue and timeout as the control transfers, acknowledged
    // with the id the page gave it (reported as ctrl_ack {request: id})
    async cmdOut(m) {
        if (!this.usb) {
            this.post('ctrl_ack', { request: m.id, ok: false });
            return;
        }
        const r = await this.commandTransfer(m.ep ? (m.ep & 0x7F) : this.cmdEp, m.data, 'id ' + m.id);
        this.post('ctrl_ack', { request: m.id, ok: r.ok });
    }

    // -----------------------------------------------------------------------------------------
    // The receive gate of the page
    // -----------------------------------------------------------------------------------------

    setRx(m) {
        const enable = !!m.enable;
        if (!enable) {
            processStage();                 // everything received before the stop still counts
            this.rxEnabled = false;
            if (core) core._core_set_rx_enabled(this.dev, 0);
            this.onRxStopped();
            return;
        }
        if (!this.rxEnabled && core) {
            core._core_reset_clock(this.dev);       // new channel start: adapter clock may restart
            this.syncTotal = 0;
            this.onRxEnable(m);                     // e.g. gs_usb: the channel runs in Elmue mode and with timestamps
            core._core_reset_stream(this.dev);      // and the record stream starts at a record boundary
        }
        this.rxEnabled = true;
        if (core) core._core_set_rx_enabled(this.dev, 1);
        if (!this.usb) return;
        this.onRxStarted(m);
        this.applyRxLayout(m);
    }

    // The receive endpoint and size the channel runs with (0 = keep). A further channel of a multi-channel adapter decides here
    // which endpoints it uses (GsUsbDevice).
    applyRxLayout(m) { this.reconfigureRx(m.ep, m.size); }

    // -----------------------------------------------------------------------------------------
    // Statistics for the page (once a second) and the watchdog of the transport
    // -----------------------------------------------------------------------------------------

    tick() {
        if (!this.usb) return;
        this.post('stats', {
            rxPerSec: this.st.rx - this.st.rxPrev, txDropped: this.st.txDropped,
            recoveries: this.st.recoveries, rxErrors: this.st.rxErrors, txErrors: this.st.txErrors,
            txGateMs: Math.round(this.st.txGateMs || 0), txXfers: this.st.txXfers, txFrames: this.st.txFrames, txEchoLost: this.st.txEchoLost || 0,    // cumulative
            txOutMs: Math.round(this.st.txOutMs || 0),                      // cumulative: time the transmit transfers took
            txOutMaxMs: Math.round(this.st.txOutMaxMs || 0)                 // the longest one since the previous stats message
        });
        this.st.txOutMaxMs = 0;
        this.st.rxPrev = this.st.rx;
        this.watchdog();
    }
}

// ---------------------------------------------------------------------------------------------
// gs_usb (candleLight / CANable) in its legacy and in the ElmueSoft protocol: configured with vendor control requests, one frame per
// bulk transfer (Elmue: several messages). While a channel runs with adapter timestamps the worker reads the adapter's clock once a second.
// ---------------------------------------------------------------------------------------------

class GsUsbDevice extends Device {
    constructor(dev) {
        super(dev);
        this.elmue = false;             // the channel runs in Elmue mode: the core needs the transmitted frames to resolve the tx echoes
        this.txCap = 0;                 // frames the worker may have on the adapter at most, 0 = what its queue holds (message tx_fifo)
        this.txNoEcho = false;          // frames go with marker 0: no tx echo, no FIFO accounting (message tx_fifo)
        this.txQueueBytes = 0;          // the adapter's transmit ring in bytes (board info), 0 = a queue of ELM_TX_FIFO frames
        this.txBlobInflight = 0;        // TX blob transfers in flight at once, 0 = TX_BLOB_INFLIGHT (message tx_fifo)

        // Clock synchronisation (GS_USB_BREQ_TIMESTAMP)
        this.syncOn = false;
        this.syncTimer = 0;
        this.syncFails = 0;
        this.syncCount = 0;
    }

    get protocolId() { return PROTO_GS; }

    async handshake(usb) {
        // A further channel: its own interface (the Elmue protocol of the CANable 2.5 gives every channel one), else the endpoints of
        // channel 0, which carry every channel in the gs_usb protocol (the frame says which)
        this.ownLayout = null;
        if (this.parent && this.opt.iface < 0) {
            const p = this.parent;
            return { layout: { rxEp: p.rxEp, txEp: p.txEp, cmdEp: 0, rxSize: p.rxSize }, info: 'channel=' + this.channel,
                     text: 'channel ' + (this.channel + 1) + ' through the endpoints of channel 1' };
        }
        const ep = inspectEndpoints(usb, Object.assign({}, USB_OPTIONS, { iface: this.opt.iface }));
        // 2048 bytes: the biggest transfer of the Elmue protocol (a blob of several frames); a legacy adapter simply
        // ends its transfers early. The page asks for the same size when it starts an Elmue channel, so no re-claim is needed.
        const layout = { rxEp: ep.rxEp, txEp: ep.txEp, cmdEp: 0, rxSize: Math.max(GS_RX_SIZE, ep.rxSize) };
        if (this.parent) this.ownLayout = layout;
        return { layout: layout, info: this.parent ? 'channel=' + this.channel : '',
                 text: (this.parent ? 'channel ' + (this.channel + 1) + ', interface ' + this.opt.iface + ': ' : '') + ep.text };
    }

    // A further channel: in the Elmue protocol it uses the endpoints of its own interface; in the gs_usb protocol every channel goes
    // through the endpoints of channel 0 (the core picks this channel's frames out of channel 0's transfers by the channel byte)
    applyRxLayout(m) {
        if (!this.parent) { super.applyRxLayout(m); return; }
        if (this.elmue && this.ownLayout) {
            this.txEp = this.ownLayout.txEp;
            this.beginRx(this.ownLayout.rxEp, m.size);
        } else {
            this.stopRx();
            this.txEp = this.parent.txEp;
        }
    }

    probeRequest() {
        return [{ requestType: 'vendor', recipient: 'interface', request: GS_USB_BREQ_BT_CONST, value: 0, index: IFACE }, 40];
    }

    // The page says whether the channel runs in Elmue mode (compact messages) and with timestamps
    onRxEnable(m) {
        this.elmue = !!m.elmue;
        this.txBlobs = this.elmue && !!m.blobs;
        this.applyInflight();
        this.txMarker = 0;
        this.txBlockedSince = 0;
        this.txQueueBytes = this.elmue ? Math.max(0, m.txQueueBytes | 0) : 0;
        if (this.elmue) core._core_set_elmue(this.dev, m.ts ? 1 : 0);
        else core._core_set_protocol(this.dev, PROTO_GS);
    }

    onRxStarted(m) { if (m.ts) this.startSync(); }
    onRxStopped() { this.stopSync(); }
    onTeardown() {
        this.elmue = false; this.txBlobs = false; this.txCap = 0; this.txNoEcho = false; this.txQueueBytes = 0; this.txBlobInflight = 0;
        this.opt.txInflight = TX_INFLIGHT;
        this.stopSync();
    }

    // Elmue echoes only carry a marker: the core keeps the frame under it until its echo arrives. The marker is given here, when the frame
    // is sent, not by the page: only the frames on the wire (at most the FIFO) hold one, so the queue can be as long as it likes and
    // a marker is never taken while its frame still waits (the page's marker, from a counter of its own, is overwritten).
    stampTx(item) {
        if (item.stamped) return;               // sent again after a stall: it keeps its marker
        const b = new Uint8Array(item.data);
        if (b.length <= ELM_MARKER_OFF || b[1] !== ELM_TX_FRAME) return;
        item.stamped = true;
        if (this.txNoEcho) { b[ELM_MARKER_OFF] = 0; return; }      // marker 0: the firmware sends no echo, nothing waits for one
        if (++this.txMarker > 255) this.txMarker = 1;
        b[ELM_MARKER_OFF] = this.txMarker;
        stageBytes(this.dev, item.ep ? (item.ep & 0x7F) : this.txEp, b, now());
    }

    drainAux() {
        this.drainEvents();                             // error reports: Elmue messages, and the error frames of the legacy protocol
        if (!this.elmue) return;
        if (this.txBlockedSince) this.pumpTx();         // echoes have freed slots of the adapter's transmit FIFO
    }

    // Error reports "E<err_id 8 hex>:<data>": bus off (0x40) and its recovery (controller restarted, 0x100; firmware 0x261213). The firmware
    // drops the frames waiting in its transmit queue at the recovery and sends no echo for them, so their room is free at once instead of
    // after ELM_TX_STALL_MS (counted as lost echoes).
    onEventText(text) {
        if (!this.elmue || text.indexOf('E') < 0) return;
        let reset = false;
        for (const line of text.split('\n')) {
            if (line.length < 9 || line[0] !== 'E') continue;
            const id = parseInt(line.substr(1, 8), 16);
            if (id & (ELM_ERID_BUS_OFF | ELM_ERID_RESTARTED)) reset = true;
        }
        if (!reset) return;
        const pending = core._core_tx_pending(this.dev);
        if (pending > 0) {
            core._core_tx_forget(this.dev);
            this.st.txEchoLost = (this.st.txEchoLost || 0) + pending;
        }
        if (this.txBlockedSince) { this.foldGateTime(now()); this.txBlockedSince = 0; this.pumpTx(); }
    }

    // The time the FIFO gate kept the queue back is counted (st.txGateMs, in the statistics): a rate limited by it is limited by the
    // echoes coming back too late, not by the page or the transfers
    foldGateTime(t) {
        if (!this.txBlockedSince) return;
        this.st.txGateMs = (this.st.txGateMs || 0) + (t - this.txGateMark);
        this.txGateMark = t;
    }

    tick() {
        if (this.txBlockedSince) this.foldGateTime(now());
        super.tick();
    }

    // Bytes a transmit message takes in the adapter's ring: 8 + the data rounded up to 4 (ElmTxQueueCost in can_protocol_elmue.h)
    static ringCost(item) {
        const n = Math.max(0, item.data.byteLength - ELM_TX_HEADER);
        return 8 + ((n + 3) & ~3);
    }

    // Room on the adapter for frames of the queue: { frames, bytes }. An older firmware queues ELM_TX_FIFO frames whatever their size and
    // drops a blob that does not fit; a firmware with a ring (txQueueBytes) holds frames by their size, keeps what fits of a blob and holds
    // the transfer back (NAK) until the rest fits. The frames on the wire are the ones waiting for their echo (see stampTx); without
    // echoes nothing tells how full the queue is: a blob is at most what the queue holds, the adapter's back pressure does the rest.
    txRoom() {
        const ring = this.txQueueBytes > 0;
        const window = ring ? ELM_TX_FRAMES_MAX : ELM_TX_FIFO;
        const cap = this.txCap > 0 ? Math.min(this.txCap, window) : window;
        if (this.txNoEcho) return { frames: ring && this.txCap <= 0 ? 255 : cap, bytes: Infinity };
        return { frames: cap - core._core_tx_pending(this.dev),
                 bytes: ring ? this.txQueueBytes - ELM_TX_RING_RESERVE - core._core_tx_pending_bytes(this.dev) : Infinity };
    }

    // Elmue: no more frames are put on the wire than the adapter's transmit queue has room for (txRoom). With TX blobs the queued frames
    // go out together, up to that room and the size of a blob.
    planTx(queue, head) {
        if (!this.elmue || !core || !this.rxEnabled) return { count: 1 };
        const waiting = queue.length - head;
        if (stageOff > 0) { core._core_process(stageOff); stageOff = 0; }    // the frames sent so far must be in the core's table
        const first = GsUsbDevice.ringCost(queue[head]);
        const full = r => r.frames < 1 || r.bytes < first;
        let room = this.txRoom();
        if (full(room) && this.txBlockedSince && now() - this.txBlockedSince >= ELM_TX_LOST_MS) {
            // frames sent before an echoed one whose echoes did not come: lost, their room is free (counted in st.txEchoLost)
            const lost = core._core_tx_forget_stale(this.dev);
            if (lost > 0) {
                this.st.txEchoLost = (this.st.txEchoLost || 0) + lost;
                room = this.txRoom();
            }
        }
        if (full(room)) {
            const t = now();
            if (!this.txBlockedSince) { this.txBlockedSince = t; this.txGateMark = t; }
            this.foldGateTime(t);
            if (t - this.txBlockedSince < ELM_TX_STALL_MS) {
                if (!this.txRetryTimer) this.txRetryTimer = setTimeout(() => { this.txRetryTimer = 0; this.pumpTx(); }, 50);
                return null;
            }
            this.warn('transmit FIFO of the adapter did not free for ' + ELM_TX_STALL_MS + ' ms (no bus partner or acknowledge?), echoes taken as lost');
            core._core_tx_forget(this.dev);
            room = this.txRoom();
        }
        this.foldGateTime(now());
        this.txBlockedSince = 0;
        if (!this.txBlobs) { this.stampTx(queue[head]); return { count: 1 }; }

        let count = 0, size = 2, bytes = 0;
        const ep = queue[head].ep;
        while (count < waiting && count < room.frames && count < 255) {
            const item = queue[head + count];
            const b = item.data;
            if (item.ep !== ep || b.byteLength < 2 || new Uint8Array(b)[1] !== ELM_TX_FRAME || size + b.byteLength > ELM_MAX_BLOB) break;
            const cost = GsUsbDevice.ringCost(item);
            if (count > 0 && bytes + cost > room.bytes) break;
            bytes += cost;
            size += b.byteLength;
            count++;
        }
        if (count < 2) { this.stampTx(queue[head]); return { count: 1 }; }
        const out = new Uint8Array(size);
        out[0] = count;
        out[1] = ELM_TX_BLOB;
        let off = 2;
        for (let i = 0; i < count; i++) {
            this.stampTx(queue[head + i]);
            const part = new Uint8Array(queue[head + i].data);
            out.set(part, off);
            off += part.length;
        }
        return { count: count, data: out.buffer };
    }

    // -----------------------------------------------------------------------------------------
    // Clock synchronisation: the adapter's timestamp is read with a control transfer; the round trip brackets the moment
    // the adapter latched it, so the middle of it is the page time of the sample (the core filters by round trip)
    // -----------------------------------------------------------------------------------------

    startSync() {
        if (this.syncOn) return;
        this.syncOn = true;
        this.syncFails = 0;
        this.syncCount = 0;
        this.scheduleSync(SYNC_FIRST_MS);
    }

    stopSync() {
        this.syncOn = false;
        clearTimeout(this.syncTimer);
        this.syncTimer = 0;
    }

    scheduleSync(ms) {
        clearTimeout(this.syncTimer);
        // queued behind the control transfers that are still waiting (the channel start), like every control transfer
        this.syncTimer = setTimeout(() => { if (this.syncOn && this.usb) this.enqueue(() => this.syncOnce()); }, ms);
    }

    async syncOnce() {
        const d = this.usb;
        if (!this.syncOn || !d || !core) return;
        let ok = false;
        const setup = { requestType: 'vendor', recipient: 'interface', request: GS_USB_BREQ_TIMESTAMP, value: 0, index: IFACE };
        const t0 = now();
        const r = await this.controlTransfer(false, setup, 4);
        const t1 = now();
        if (this.usb !== d) return;                 // the adapter is gone (controlTransfer ended the session)
        if (r.ok && r.data && r.data.byteLength >= 4 && this.syncOn) {
            processStage();                         // frames received so far are mapped with the estimate they were received under
            core._core_clock_sample(this.dev, new DataView(r.data).getUint32(0, true), (t0 + t1) / 2, t1 - t0);
            this.noteAlive();                       // the control pipe answered: no liveness probe needed
            this.postSync();
            ok = true;
        }
        if (!this.syncOn) return;
        if (ok) {
            this.syncFails = 0;
        } else if (++this.syncFails >= SYNC_FAILS_MAX) {
            this.warn('does not answer the clock request, synchronisation stopped');
            this.syncOn = false;
            return;
        }
        this.syncCount++;
        this.scheduleSync(this.syncCount < SYNC_BURST ? SYNC_BURST_MS : SYNC_MS);
    }
}

// ---------------------------------------------------------------------------------------------
// PEAK PCAN-USB FD (uCAN): commands are bulk OUT transfers, frames and reports are records on a shared bulk IN endpoint. The adapter
// pushes calibration records (its clock), whose statistics are posted when a new one arrived.
// ---------------------------------------------------------------------------------------------

class PcanDevice extends Device {
    get protocolId() { return PROTO_PCAN; }

    async handshake(usb) {
        const hs = await pcanHandshake(usb);
        return {
            layout: { rxEp: hs.layout.rxEp, txEp: hs.layout.txEp, cmdEp: hs.layout.cmdOut, rxSize: PCAN_RX_SIZE },
            info: hs.info,
            text: describeEndpoints(usb, IFACE) || ('CMD OUT ' + hs.layout.cmdOut + ', CMD IN ' + hs.layout.cmdIn + ', MSG IN ' + hs.layout.rxEp + ', MSG OUT ' + hs.layout.txEp)
        };
    }

    probeRequest() {
        return [{ requestType: 'vendor', recipient: 'other', request: PCAN_VREQ_INFO, value: PCAN_VREQ_INFO_FIRMWARE, index: 0 }, 36];
    }

    drainAux() {
        this.drainEvents();
        if (this.rxEnabled) {
            const ptr = core._core_clock_stats(this.dev);
            if (new Float64Array(core.HEAPU8.buffer, ptr, 1)[0] !== this.syncTotal) this.postSync();
        }
    }
}

// ---------------------------------------------------------------------------------------------
// One serial (SLCAN) adapter. The port itself is owned by serial_worker.js; this context stages the bytes it
// delivers into the shared core and turns the core's reply tokens into command acknowledgements.
// ---------------------------------------------------------------------------------------------

const utf8 = new TextDecoder();

class SerialDevice {
    constructor(dev) {
        this.dev = dev;
        this.epoch = 0;
        this.isOpen = false;
        this.opening = false;
        this.rxEnabled = false;
        this.chain = Promise.resolve();
        // Commands that wait for a reply, oldest first. SLCAN replies carry no id, they come in command order.
        this.pending = [];
        this.st = { rx: 0, rxPrev: 0, rxErrors: 0, txDropped: 0, txErrors: 0, recoveries: 0 };
        this.port = { rxErrors: 0, txErrors: 0, txDropped: 0 };
    }

    get active() { return this.isOpen; }

    post(type, fields, transfer) {
        const msg = fields || {};
        msg.type = type;
        msg.dev = this.dev;
        msg.epoch = this.epoch;
        self.postMessage(msg, transfer || []);
    }

    enqueue(fn) {
        this.chain = this.chain.then(fn).catch(err => console.error('[usb_worker] dev ' + this.dev + ' command failed:', err));
    }

    async open(m) {
        if (this.isOpen || this.opening) await this.close(null, true);
        this.epoch = m.epoch;
        try {
            await coreReady;
        } catch (err) {
            this.post('closed', { reason: 'CAN core module failed to load: ' + errText(err) });
            return;
        }
        if (!serialLink) {
            this.post('closed', { reason: 'the serial worker is not available' });
            return;
        }
        this.opening = true;
        core._core_set_protocol(this.dev, PROTO_SLCAN);       // fresh stream, gate open until the page says otherwise
        serialLink.postMessage({ type: 'sopen', dev: this.dev, epoch: this.epoch, baud: m.baud | 0 });
    }

    async close(reason, silent) {
        if (!this.isOpen && !this.opening) {
            if (!silent) this.post('closed', { reason: reason || '' });
            return;
        }
        this.teardown();
        if (serialLink) serialLink.postMessage({ type: 'sclose', dev: this.dev });
        if (!silent) this.post('closed', { reason: reason || '' });
    }

    // Everything the serial worker reports about this port
    onLink(m) {
        if (m.epoch !== this.epoch) return;
        switch (m.type) {
            case 'sopened':
                if (!this.opening) return;
                this.opening = false;
                this.isOpen = true;
                this.st.rxPrev = this.st.rx;
                updateTimers();
                this.post('opened', { eps: m.eps, rxEp: 0, txEp: 0, protocol: PROTO_SLCAN, info: m.info || '' });
                break;
            case 'sclosed':
                if (this.isOpen || this.opening) {
                    this.teardown();
                    this.post('closed', { reason: m.reason || '' });
                }
                break;
            case 'srx':
                if (!this.isOpen || !core) return;
                this.st.rx++;
                stageBytes(this.dev, 0x80, new Uint8Array(m.buf), m.t - mainOrigin);
                break;
            case 'swack': {
                // The write finished. A reply may already have been matched (it can overtake this message).
                const i = this.pending.findIndex(p => p.id === m.id);
                if (i < 0) break;
                const p = this.pending[i];
                if (!m.ok || !p.expectReply) {
                    this.pending.splice(i, 1);
                    clearTimeout(p.timer);
                    this.post('ctrl_ack', { request: p.id, ok: !!m.ok });
                }
                break;
            }
            case 'sstats':
                this.port = { rxErrors: m.rxErrors, txErrors: m.txErrors, txDropped: m.txDropped };    // counted by the serial worker
                break;
        }
    }

    replyTimeout(p) {
        const i = this.pending.indexOf(p);
        if (i < 0) return;
        this.pending.splice(i, 1);
        console.warn('[usb_worker] dev ' + this.dev + ' no reply to command ' + p.id);
        this.post('ctrl_ack', { request: p.id, ok: false });
    }

    // Reply tokens of the core: "K" ok, "E<c>" error, "L<text>" any other line, one per '\n'
    drainReplies() {
        const n = core._core_take_replies(this.dev);
        if (n <= 0) return;
        const ptr = core._core_reply_ptr();
        const text = utf8.decode(core.HEAPU8.subarray(ptr, ptr + n));
        for (const tok of text.split('\n')) {
            if (!tok) continue;
            const kind = tok[0];
            const head = this.pending.find(p => p.expectReply);     // replies come in command order
            if (kind === 'L') {
                if (head && head.wantLine) {
                    this.pending.splice(this.pending.indexOf(head), 1);
                    clearTimeout(head.timer);
                    const ab = new TextEncoder().encode(tok.substring(1)).buffer;
                    this.post('ctrl_in', { request: head.id, data: ab }, [ab]);
                }
                continue;       // other text (debug output, TX markers): nothing waits for it
            }
            if (!head) {
                if (kind === 'E') this.st.txErrors++;                // error reply to a transmitted frame
                continue;
            }
            this.pending.splice(this.pending.indexOf(head), 1);
            clearTimeout(head.timer);
            // a line was expected but the adapter answered with a plain ack/error: the command failed
            this.post('ctrl_ack', { request: head.id, ok: kind === 'K' && !head.wantLine });
        }
    }

    // Text command (one line, '\r' terminated). id is given back in the acknowledgement; the version request
    // (id SLCAN_ID_VERSION) is answered with a text line instead.
    cmdOut(m) {
        if (!this.isOpen || !serialLink) {
            this.post('ctrl_ack', { request: m.id, ok: false });
            return;
        }
        const bytes = new Uint8Array(m.data);
        const noReply = bytes.length === 2 && bytes[0] === 0x43 && bytes[1] === 0x0D;    // "C\r" is never answered
        const p = { id: m.id, expectReply: !noReply, wantLine: m.id === SLCAN_ID_VERSION, timer: 0 };
        if (p.expectReply) p.timer = setTimeout(() => this.replyTimeout(p), REPLY_TIMEOUT_MS);   // covers the write and the reply
        this.pending.push(p);
        serialLink.postMessage({ type: 'swrite', dev: this.dev, epoch: this.epoch, data: m.data, id: m.id || 1 }, [m.data]);
    }

    control(m) {
        if (m.type === 'ctrl_out') this.post('ctrl_ack', { request: m.request, ok: false });    // serial adapters have no control pipe
    }

    enqueueTx(data) {
        if (!this.isOpen || !serialLink) { this.st.txDropped++; return; }
        serialLink.postMessage({ type: 'swrite', dev: this.dev, epoch: this.epoch, data: data, id: 0 }, [data]);
    }

    setRx(m) {
        const enable = !!m.enable;
        if (!core) return;
        if (!enable) {
            processStage();                 // everything received before the stop still counts
            this.rxEnabled = false;
            core._core_set_rx_enabled(this.dev, 0);
            return;
        }
        if (!this.rxEnabled) {
            processStage();
            core._core_reset_clock(this.dev);
            core._core_reset_stream(this.dev);
            core._core_set_rx_enabled(this.dev, 1);
        }
        this.rxEnabled = true;
    }

    teardown() {
        if (this.isOpen || this.opening) publishTick();
        this.isOpen = false;
        this.opening = false;
        this.rxEnabled = false;
        if (core) core._core_set_rx_enabled(this.dev, 1);
        for (const p of this.pending) {
            clearTimeout(p.timer);
            this.post('ctrl_ack', { request: p.id, ok: false });
        }
        this.pending = [];
        updateTimers();
    }

    tick() {
        if (!this.isOpen) return;
        // own counters: frames the adapter refused (error reply) and writes dropped here; the port's: stream errors
        const p = this.port;
        this.post('stats', {
            rxPerSec: this.st.rx - this.st.rxPrev, txDropped: this.st.txDropped + p.txDropped,
            recoveries: 0, rxErrors: this.st.rxErrors + p.rxErrors, txErrors: this.st.txErrors + p.txErrors
        });
        this.st.rxPrev = this.st.rx;
    }
}

// ---------------------------------------------------------------------------------------------
// Shared timers: snapshot publishing and watchdog run while at least one adapter is open
// ---------------------------------------------------------------------------------------------

function updateTimers() {
    const open = devices.some(x => x && x.active);
    if (open) {
        if (pubTimer === null) pubTimer = setInterval(publishTick, PUBLISH_MS);
        if (wdTimer === null) wdTimer = setInterval(watchdogTick, WATCHDOG_MS);
    } else {
        if (pubTimer !== null) { clearInterval(pubTimer); pubTimer = null; }
        if (wdTimer !== null) { clearInterval(wdTimer); wdTimer = null; }
    }
}

function watchdogTick() {
    for (const d of devices) if (d) d.tick();
}

// ---------------------------------------------------------------------------------------------
// CAN core: staging, periodic snapshots with credit-based flow control
// ---------------------------------------------------------------------------------------------

// Copies one received chunk into the core's staging buffer as [u16 len][u8 dev][u8 ep][f64 time][bytes];
// host_ms is on the page's performance.now() timeline
function stageBytes(dev, ep, bytes, hostMs) {
    const len = bytes.byteLength;
    if (len > 0xFFFF || len === 0) return;
    if (stageOff + STAGE_REC_HEADER + len > stageCap) processStage();

    stageHdr.setUint16(0, len, true);
    stageHdr.setUint8(2, dev);
    stageHdr.setUint8(3, ep);
    stageHdr.setFloat64(4, hostMs, true);

    const heap = core.HEAPU8;           // re-read on every use: the heap may be replaced on growth
    heap.set(stageHdrBytes, stagePtr + stageOff);
    heap.set(bytes, stagePtr + stageOff + STAGE_REC_HEADER);
    stageOff += STAGE_REC_HEADER + len;
}

function processStage() {
    if (stageOff > 0 && core) {
        core._core_process(stageOff);
        stageOff = 0;
        // serial adapters: the lines that were not frames are answers to commands
        for (const d of devices) {
            if (d instanceof SerialDevice) { if (d.isOpen) d.drainReplies(); }
            else if (d && d.usb) d.drainAux();
        }
    }
}

// Publishes at most one snapshot per tick. Without a credit nothing is published and the core keeps
// aggregating: updates of one ID coalesce, the trace queue is bounded, so a slow page costs
// resolution but never memory.
function publishTick() {
    if (!core) return;
    processStage();
    // the transmit counters of every adapter, about once a display frame when they changed: the page keeps its frames in the queue
    // topped up by them (benchmark: keep the worker's queue full)
    for (const d of devices) {
        if (!d || !d.usb || !d.st) continue;
        const taken = d.st.txFrames | 0, dropped = d.st.txDropped | 0;
        if (taken === d.txqTaken && dropped === d.txqDropped) continue;
        d.txqTaken = taken;
        d.txqDropped = dropped;
        d.post('txq', { taken: taken, dropped: dropped });
    }
    if (credits <= 0) return;
    const n = core._core_publish();
    if (n <= 0) return;
    const buf = pool.pop() || new ArrayBuffer(snapCap);
    new Uint8Array(buf, 0, n).set(core.HEAPU8.subarray(outPtr, outPtr + n));
    credits--;
    self.postMessage({ type: 'snapshot', buf: buf, used: n }, [buf]);
}

function returnBuffer(buf) {
    if (buf && buf.byteLength === snapCap && pool.length < BATCH_CREDITS) pool.push(buf);
    if (credits < BATCH_CREDITS) credits++;
}

// Commands from the page that act on the core state. They run after the already received frames
// have been processed, so a "clear" also removes everything that arrived before it.
function coreCommand(m) {
    coreReady.then(() => {
        processStage();
        switch (m.op) {
            case 1: core._core_clear_table(); break;
            case 2: core._core_clear_trace(); break;
            case 3: core._core_set_trace_enabled(m.arg ? 1 : 0); break;
        }
    }, () => {});
}

// ---------------------------------------------------------------------------------------------
// Command dispatch
// ---------------------------------------------------------------------------------------------

self.onmessage = (ev) => {
    const m = ev.data;
    switch (m.type) {
        case 'init': mainOrigin = m.timeOrigin; return;
        case 'ret':  returnBuffer(m.buf); return;
        case 'core': coreCommand(m); return;
        case 'serial_link':
            serialLink = m.port;
            serialLink.onmessage = onSerialMessage;
            return;
    }

    const n = m.dev;
    if (!Number.isInteger(n) || n < 0 || n >= MAX_DEVICES) return;
    let d = devices[n];

    if (m.type === 'open') {
        // A slot is a PEAK adapter, another USB adapter (gs_usb) or a serial port, each with a context class of its own; reusing
        // the slot for another kind replaces the context. The protocol is forced by the page or chosen from the USB ids.
        const Kind = m.transport === 'serial' ? SerialDevice
            : ((m.protocol === PROTO_PCAN || (m.protocol !== PROTO_GS && detectProtocol(m.vid, m.pid) === PROTO_PCAN)) ? PcanDevice : GsUsbDevice);
        if (d && d.constructor !== Kind) {
            d.close(null, true);
            d = devices[n] = null;
        }
        if (!d) d = devices[n] = new Kind(n);
        d.enqueue(() => d.open(m));
        return;
    }
    if (!d) return;                         // command for a device that was never opened

    switch (m.type) {
        case 'close':    d.enqueue(() => d.close('closed by host', false)); break;
        case 'ctrl_out':
        case 'ctrl_in':  d.enqueue(() => d.control(m)); break;
        case 'cmd_out':  d.enqueue(() => d.cmdOut(m)); break;
        case 'tx':       d.enqueueTx(m.data, m.ep); break;
        case 'rx':       d.setRx(m); break;
        case 'tx_fifo':
            if (d.txCap === undefined) break;
            d.txCap = Math.max(0, Math.min(ELM_TX_FRAMES_MAX, m.slots | 0));      // 0: what the adapter's queue holds
            d.txNoEcho = !!m.noEcho;
            d.txBlobInflight = Math.max(0, Math.min(TX_BLOB_INFLIGHT_MAX, m.inflight | 0));
            d.applyInflight();
            d.pumpTx();
            break;
    }
};

// Messages from serial_worker.js (received bytes, open/close results, write acknowledgements)
function onSerialMessage(ev) {
    const m = ev.data;
    const d = Number.isInteger(m.dev) ? devices[m.dev] : null;
    if (d instanceof SerialDevice) d.onLink(m);
}

if (typeof navigator !== 'undefined' && navigator.usb) {
    navigator.usb.addEventListener('disconnect', (ev) => {
        // Prefer object identity: identical adapters without serial number look the same otherwise
        const open = devices.filter(x => x && x.usb && !x.parent);      // channel 0 takes the other channels with it
        let hit = open.find(x => x.usb === ev.device);
        if (!hit) {
            const same = open.filter(x => sameDevice(ev.device, x.usb));
            if (same.length === 1) hit = same[0];
        }
        if (hit) hit.lost('device disconnected');
    });
}
