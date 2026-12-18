'use strict';
// Tests of usb_worker.js (the real worker and the real can_core.wasm) against mock USB adapters:
//   * a CANable 2.5 (gs_usb, Elmue protocol): receive transfers of 2048 bytes, transmit staging, blob with echo / bus load / error / frame,
//     event lines, the clock requests and their statistics, the switch back to the legacy protocol
//   * a PEAK PCAN-USB FD: records with calibration, bus load, error and status; no clock request
//   * a slot that changes from one adapter kind to another
// Usage: node tests/test_workers.js <build/multi directory> <directory of usb_worker.js, apps/dearfdcan_web> [build/tmp/single/usb_worker_bundle.js]
// With the third argument the same checks run against the packed worker of the single-file build (core, libraries and worker in one script).
const { sleep, createChecks, createMockDevice, createHarness, le32 } = require('./worker_harness');
const BUILD = process.argv[2], SRC = process.argv[3];
const PACKED = process.argv[4] || null;     // optional: the --pre-js file of the single-file build (build/tmp/single/usb_worker_bundle.js)
const C = createChecks();
const check = C.check;

async function testGsUsbElmue() {
    let adapterBase = 1_000_000;
    const mock = createMockDevice(0x1D50, 0x606F, 'ELM1', (setup, len, st) => {
        const dv = new DataView(new ArrayBuffer(len));
        if (setup.request === 6) dv.setUint32(0, (adapterBase + Math.round((performance.now() - st.t0) * 1000 * 1.00005)) >>> 0, true);
        if (setup.request === 25) {                       // ELM_BREQ_GET_PIN_STATUS: PA5 is high, PA11 (USB) is refused
            if (setup.value === 0x1B) return 'stall';
            dv.setUint16(0, setup.value === 0x15 ? 1 : 0, true);
        }
        return dv;
    });
    const adapterUs = () => (adapterBase + Math.round((performance.now() - mock.t0) * 1000 * 1.00005)) >>> 0;
    const h = createHarness(BUILD, SRC, mock, PACKED);
    h.send({ type: 'init', timeOrigin: performance.timeOrigin });
    h.send({ type: 'open', dev: 0, epoch: 1, vid: 0x1D50, pid: 0x606F, serial: 'ELM1' });
    const opened = await h.waitFor(m => m.type === 'opened', 3000, 'opened', C);
    check(opened && opened.protocol === 0, 'gs: opened as gs_usb');

    // the channel start in Elmue mode: the page asks for 2048 byte transfers, which is the size of the pending ones already
    h.send({ type: 'rx', dev: 0, enable: true, ep: 0, size: 2048, elmue: true, ts: true });
    await sleep(50);
    check(mock.rxWaiters.length === 6 && mock.rxWaiters.every(w => w.len === 2048), 'gs: six transferIn of 2048 bytes pending (got ' + mock.rxWaiters.map(w => w.len) + ')');

    // TX: the page stages an Elmue transmit message; the worker hands it to the core and to the bus
    const txMsg = new Uint8Array([9, 10, 0, 0x22, 0x02, 0, 0, 0x2B, 0xEE]);
    h.send({ type: 'tx', dev: 0, ep: 0, data: txMsg.buffer.slice(0) });
    await sleep(30);
    check(mock.txOut.length === 1 && mock.txOut[0].ep === 2 && mock.txOut[0].data.length === 9, 'gs: tx transfer reached the endpoint');
    const sentMarker = mock.txOut.length ? mock.txOut[0].data[7] : 0;
    check(sentMarker === 1, 'gs: the worker gave the frame its own marker (' + sentMarker + ', the page had 0x2B)');

    // RX transfer: a blob with the echo of that frame, bus load, an error report and a received frame (all with timestamps)
    const echoMsg = [7, 11, sentMarker]; le32(echoMsg, adapterUs());
    const busload = [3, 15, 55];
    const err = [0, 13]; le32(err, 0x80); err.push(0, 0x08, 0x04, 0, 0, 0, 5, 0); le32(err, adapterUs()); err[0] = err.length;
    const frame = [0, 12, 0]; le32(frame, 0x1AA); le32(frame, adapterUs()); frame.push(9, 8, 7); frame[0] = frame.length;
    mock.pushRx([4, 17, ...echoMsg, ...busload, ...err, ...frame]);
    const snap = await h.waitFor(m => m.type === 'snapshot', 2000, 'snapshot', C);
    const events = await h.waitFor(m => m.type === 'events', 2000, 'events', C);
    check(events && /U55\n/.test(events.text) && /E00000080:0008040000000500\n/.test(events.text), 'gs: events ' + (events && JSON.stringify(events.text)));
    if (snap) {
        const dv = new DataView(snap.buf, 0, snap.used);
        const nTable = dv.getUint32(8, true), nTrace = dv.getUint32(12, true), tRec = dv.getUint32(16, true), trRec = dv.getUint32(20, true);
        check(nTrace === 3, 'gs: three trace entries (' + nTrace + ')');
        if (nTrace !== 3) return h;
        const base = 80 + nTable * tRec;
        const entry = i => { const o = base + i * trRec + 8; return { id: dv.getUint32(o, true), echo: dv.getUint8(o + 21), hw: dv.getUint8(o + 22), err: dv.getUint8(o + 23), marker: dv.getUint8(o + 24), data0: dv.getUint8(o + 27), len: dv.getUint8(o + 27 + 64) }; };
        const e0 = entry(0), e1 = entry(1), e2 = entry(2);
        check(e0.echo === 1 && e0.id === 0x222 && e0.data0 === 0xEE && e0.marker === sentMarker && e0.hw === 1, 'gs: echo resolved to the sent frame ' + JSON.stringify(e0));
        check(e1.err === 1 && e1.id === 0x80, 'gs: error entry');
        check(e2.echo === 0 && e2.id === 0x1AA && e2.len === 3 && e2.data0 === 9, 'gs: rx frame ' + JSON.stringify(e2));
    }

    // clock synchronisation: a burst of requests, then statistics messages
    await sleep(1500);
    const tsReq = mock.ctrlLog.filter(c => c.request === 6);
    check(tsReq.length >= 8, 'gs: timestamp requests during the burst: ' + tsReq.length);
    const syncs = h.posted.filter(m => m.type === 'sync');
    check(syncs.length === tsReq.length || syncs.length === tsReq.length - 1, 'gs: one sync message per answered request (' + syncs.length + ' / ' + tsReq.length + ')');
    const last = syncs[syncs.length - 1];
    check(last && last.s[0] === syncs.length && last.s[1] >= 3 && last.s[5] > 0 && last.s[5] < 20 && last.s[8] === 0, 'gs: sync statistics look sane ' + JSON.stringify(last && last.s.map(x => +x.toFixed(2))));
    check(!mock.ctrlLog.some(c => c.request === 4), 'gs: no liveness probe needed while the clock requests are answered');

    // stop: no more requests
    h.send({ type: 'rx', dev: 0, enable: false });
    await sleep(100);
    const n = mock.ctrlLog.filter(c => c.request === 6).length;
    await sleep(1300);
    check(mock.ctrlLog.filter(c => c.request === 6).length === n, 'gs: no timestamp requests after the channel stopped');

    // legacy channel (no Elmue): a frame in the 20 byte legacy format is parsed, no clock requests without the timestamp flag
    h.posted.length = 0;
    h.send({ type: 'rx', dev: 0, enable: true, ep: 0, size: 0, elmue: false, ts: false });
    await sleep(30);
    const legacy = new Uint8Array(20); new DataView(legacy.buffer).setUint32(0, 0xFFFFFFFF, true); new DataView(legacy.buffer).setUint32(4, 0x55, true); legacy[8] = 2; legacy[12] = 0xA1; legacy[13] = 0xA2;
    mock.pushRx(legacy);
    const snap2 = await h.waitFor(m => m.type === 'snapshot', 2000, 'legacy snapshot', C);
    check(snap2 && new DataView(snap2.buf).getUint32(12, true) === 1, 'gs: legacy frame parsed after switching back');
    await sleep(1300);
    check(mock.ctrlLog.filter(c => c.request === 6).length === n, 'gs: no timestamp requests without the ts flag');

    // control IN with an id: the answer carries the id, and a refused request is answered with no data (without an id: not at all)
    h.send({ type: 'ctrl_in', dev: 0, request: 25, value: 0x15, index: 0, length: 2, id: 0x1015 });
    h.send({ type: 'ctrl_in', dev: 0, request: 25, value: 0x1B, index: 0, length: 2, id: 0x101B });
    h.send({ type: 'ctrl_in', dev: 0, request: 25, value: 0x1B, index: 0, length: 2 });
    h.send({ type: 'ctrl_in', dev: 0, request: 25, value: 0x15, index: 0, length: 2 });
    await h.waitFor(m => m.type === 'ctrl_in' && m.request === 25, 2000, 'untagged pin answer', C);
    const pinAnswers = h.posted.filter(m => m.type === 'ctrl_in' && (m.request & 0xF000) === 0x1000);
    check(pinAnswers.length === 2 && pinAnswers[0].request === 0x1015 && new Uint8Array(pinAnswers[0].data)[0] === 1,
          'gs: tagged control IN answered with its id');
    check(pinAnswers[1] && pinAnswers[1].request === 0x101B && pinAnswers[1].data.byteLength === 0, 'gs: refused tagged control IN answered with no data');
    check(h.posted.filter(m => m.type === 'ctrl_in' && m.request === 25).length === 1, 'gs: refused untagged control IN not answered');
    h.send({ type: 'close', dev: 0 });
    await sleep(50);
    return h;
}

// Elmue transmit: queued frames go out as TX blobs, and no more frames than the adapter's FIFO has free slots are on the wire
async function testElmueTxBlobs() {
    const mock = createMockDevice(0x1D50, 0x606F, 'ELM2', () => null);
    const h = createHarness(BUILD, SRC, mock, PACKED);
    h.send({ type: 'init', timeOrigin: performance.timeOrigin });
    h.send({ type: 'open', dev: 0, epoch: 1, vid: 0x1D50, pid: 0x606F, serial: 'ELM2' });
    await h.waitFor(m => m.type === 'opened', 3000, 'opened', C);
    h.send({ type: 'rx', dev: 0, enable: true, ep: 0, size: 2048, elmue: true, ts: false, blobs: true });
    await sleep(50);

    // the frames in the transfers written so far: [{marker, id}] in the order of the wire; blobs are checked for their format
    let badBlob = 0, blobs = 0, singles = 0;
    const wire = () => {
        const frames = [];
        badBlob = 0; blobs = 0; singles = 0;
        for (const t of mock.txOut) {
            const d = t.data;
            if (d[1] === 10) { singles++; frames.push({ marker: d[7], id: d[3] | (d[4] << 8) }); continue; }
            if (d[1] !== 16 || d.length > 2048) { badBlob++; continue; }
            blobs++;
            let off = 2, n = 0;
            while (off < d.length) { const sz = d[off]; if (sz < 8 || d[off + 1] !== 10) { badBlob++; break; } frames.push({ marker: d[off + 7], id: d[off + 3] | (d[off + 4] << 8) }); off += sz; n++; }
            if (off !== d.length || n !== d[0]) badBlob++;
        }
        return frames;
    };
    const frameMsg = i => new Uint8Array([9, 10, 0, i & 255, 0x01, 0, 0, i, 0xA0 + (i & 15)]).buffer;
    const sendFrames = (from, to) => { for (let i = from; i <= to; i++) h.send({ type: 'tx', dev: 0, ep: 0, data: frameMsg(i) }); };
    const echoes = (from, to) => { const m = [0, 17]; for (let i = from; i <= to; i++) m.push(7, 11, i, 0, 0, 0, 0); m[0] = to - from + 1; return m; };

    // a burst: whatever queued up behind the first transfers is merged; every frame on the wire once, in order
    sendFrames(1, 30);
    await sleep(100);
    let f = wire();
    check(f.length === 30 && f.every((x, i) => x.marker === i + 1 && x.id === 0x100 + i + 1), 'txblob: 30 frames on the wire in order (' + f.length + ')');
    check(blobs >= 1 && badBlob === 0, 'txblob: ' + blobs + ' blob(s) and ' + singles + ' single transfers, well formed (bad: ' + badBlob + ')');

    // 100 frames while no echo comes back: the adapter's FIFO takes 64
    mock.txOut.length = 0;
    sendFrames(31, 130);
    await sleep(200);
    f = wire();
    check(f.length === 34, 'txblob: only the free FIFO slots are used (' + f.length + ' more frames after 30 unechoed, 34 expected)');
    check(badBlob === 0, 'txblob: blobs well formed while limited');

    // the echoes of 1..30 free their slots: more frames go out (the rest stays out while 64 are unechoed)
    mock.pushRx(echoes(1, 30));
    await sleep(200);
    f = wire();
    check(f.length === 64, 'txblob: echoes free slots, 64 frames on the wire in total (' + f.length + ')');
    check(f.every((x, i) => x.marker === i + 31) , 'txblob: order kept across the limit');

    // no echoes at all: after the stall time the rest goes out and the worker says so
    await sleep(1300);
    f = wire();
    check(f.length === 100, 'txblob: stalled echoes are given up, the remaining frames go out (' + f.length + ')');
    check(h.posted.some(m => m.type === 'log' && /did not free/.test(m.text)), 'txblob: the stall is reported in the log');

    // the statistics tell how the transmit path worked: transfers, frames in them, and the time the FIFO gate held the queue back
    await sleep(1100);
    const stats = h.posted.filter(m => m.type === 'stats');
    const lastStats = stats[stats.length - 1];
    check(lastStats && lastStats.txFrames >= 130 && lastStats.txXfers > 0 && lastStats.txXfers < lastStats.txFrames, 'txblob: statistics count transfers and the frames in them (' + JSON.stringify(lastStats) + ')');
    check(lastStats && lastStats.txGateMs >= 900, 'txblob: statistics count the time the FIFO gate held the queue (' + (lastStats && lastStats.txGateMs) + ' ms)');

    // a legacy-like channel (no blobs flag): one frame per transfer
    h.send({ type: 'rx', dev: 0, enable: false });
    await sleep(30);
    h.send({ type: 'rx', dev: 0, enable: true, ep: 0, size: 2048, elmue: true, ts: false });
    await sleep(30);
    mock.txOut.length = 0;
    sendFrames(200, 210);
    await sleep(100);
    wire();
    check(blobs === 0 && singles === 11, 'txblob: without the blobs flag every frame is its own transfer (' + singles + ')');

    // the page can lower the number of FIFO slots the worker fills (11 frames are unechoed now: 16 slots leave 5)
    h.send({ type: 'tx_fifo', dev: 0, slots: 16 });
    sendFrames(211, 230);
    await sleep(200);
    f = wire();
    check(f.length === 16, 'tx_fifo: with 16 slots only 5 more frames go out (' + f.length + ' on the wire in all, 16 expected)');

    // without echoes: marker 0, nothing waits for an echo (the FIFO count does not hold them back), a blob is at most the slots
    mock.txOut.length = 0;
    h.send({ type: 'tx_fifo', dev: 0, slots: 8, noEcho: true });   // the held frames may go at once
    sendFrames(240, 259);
    await sleep(200);
    f = wire();
    // the 15 frames the 16 slots held back go too: nothing counts the FIFO any more
    check(f.length === 35 && f.every(x => x.marker === 0), 'tx_fifo noEcho: the 15 held frames and the 20 new ones go out with marker 0 (' + f.length + ', markers ' + [...new Set(f.map(x => x.marker))] + ')');
    check(mock.txOut.every(t => t.data[1] !== 16 || t.data[0] <= 8), 'tx_fifo noEcho: no blob holds more than the 8 slots');
    h.send({ type: 'tx_fifo', dev: 0, slots: 64 });
    h.send({ type: 'close', dev: 0 });
    await sleep(50);
}

// Echoes that the adapter loses: once a later frame was echoed the earlier ones are given up after 100 ms (not 1 s). The worker gives the
// markers when it sends, so a long queue never reuses the marker of a frame that still waits
async function testElmueLostEchoes() {
    const mock = createMockDevice(0x1D50, 0x606F, 'ELM3', () => null);
    const h = createHarness(BUILD, SRC, mock, PACKED);
    h.send({ type: 'init', timeOrigin: performance.timeOrigin });
    h.send({ type: 'open', dev: 0, epoch: 1, vid: 0x1D50, pid: 0x606F, serial: 'ELM3' });
    await h.waitFor(m => m.type === 'opened', 3000, 'opened', C);
    h.send({ type: 'rx', dev: 0, enable: true, ep: 0, size: 2048, elmue: true, ts: false, blobs: true });
    await sleep(50);

    const markers = () => {
        const out = [];
        for (const t of mock.txOut) {
            const d = t.data;
            if (d[1] === 10) { out.push(d[7]); continue; }
            let off = 2;
            while (off < d.length) { out.push(d[off + 7]); off += d[off]; }
        }
        return out;
    };
    const frameMsg = i => new Uint8Array([9, 10, 0, 0x55, 0x01, 0, 0, i, 0xA0]).buffer;
    const echo = list => { const m = [list.length, 17]; for (const i of list) m.push(7, 11, i, 0, 0, 0, 0); return m; };

    // 64 frames fill the FIFO; only the echo of the last one comes back (the adapter lost the other 63)
    for (let i = 1; i <= 64; i++) h.send({ type: 'tx', dev: 0, ep: 0, data: frameMsg(i) });
    await sleep(100);
    check(markers().length === 64, 'lost echoes: 64 frames fill the FIFO (' + markers().length + ')');
    for (let i = 65; i <= 80; i++) h.send({ type: 'tx', dev: 0, ep: 0, data: frameMsg(i) });
    await sleep(60);
    mock.pushRx(echo([64]));
    await sleep(350);
    check(markers().length === 80, 'lost echoes: given up within 100 ms once a later frame was echoed (' + markers().length + ' frames on the wire, 80 expected)');
    check(!h.posted.some(m => m.type === 'log' && /did not free/.test(m.text)), 'lost echoes: no 1 s stall');
    await sleep(1100);
    const st = h.posted.filter(m => m.type === 'stats').pop();
    check(st && st.txEchoLost === 63, 'lost echoes: counted in the statistics (' + (st && st.txEchoLost) + ')');

    // 400 frames at once (the page's markers all 1) while 65..80 still wait: nothing is dropped, the FIFO's free 48 slots go out with the
    // worker's next markers 81..128, none of them one that waits
    mock.txOut.length = 0;
    const dropped0 = st ? st.txDropped : 0;
    for (let i = 0; i < 400; i++) h.send({ type: 'tx', dev: 0, ep: 0, data: frameMsg(1) });
    await sleep(300);
    const m2 = markers();
    check(m2.length === 48 && m2.every((x, i) => x === 81 + i), 'markers: given by the worker when sent, 48 more frames with 81..128 (' + m2.length + ': ' + m2.slice(0, 3) + ' ...)');
    await sleep(900);
    const st2 = h.posted.filter(m => m.type === 'stats').pop();
    check(st2 && st2.txDropped === dropped0, 'markers: a long queue drops nothing (' + (st2 && st2.txDropped - dropped0) + ')');
    h.send({ type: 'close', dev: 0 });
    await sleep(50);
}

// A firmware with a transmit ring (board info tells its size in bytes): the worker fills it by the size of the frames, 8 + the data rounded
// up to 4 per frame, keeping 72 bytes free; without echoes a blob may carry up to 255 frames, the adapter's NAK paces it
async function testElmueTxRing() {
    const mock = createMockDevice(0x1D50, 0x606F, 'ELM4', () => null);
    const h = createHarness(BUILD, SRC, mock, PACKED);
    h.send({ type: 'init', timeOrigin: performance.timeOrigin });
    h.send({ type: 'open', dev: 0, epoch: 1, vid: 0x1D50, pid: 0x606F, serial: 'ELM4' });
    await h.waitFor(m => m.type === 'opened', 3000, 'opened', C);
    // room for 20 frames of 1 data byte (12 bytes each) or 3 of 64 bytes (72 each)
    h.send({ type: 'rx', dev: 0, enable: true, ep: 0, size: 2048, elmue: true, ts: false, blobs: true, txQueueBytes: 72 + 240 });
    await sleep(50);
    const count = () => { let n = 0; for (const t of mock.txOut) n += t.data[1] === 16 ? t.data[0] : 1; return n; };
    const markers = () => { const m = []; for (const t of mock.txOut) { const d = t.data; if (d[1] === 10) { m.push(d[7]); continue; } let off = 2; while (off < d.length) { m.push(d[off + 7]); off += d[off]; } } return m; };
    const small = i => new Uint8Array([9, 10, 0, i & 255, 0x02, 0, 0, 0, i & 255]).buffer;
    const big = i => { const b = new Uint8Array(72); b[0] = 72; b[1] = 10; b[2] = 1; b[3] = i & 255; b[4] = 0x03; return b.buffer; };
    const echoes = (from, to) => { const m = [0, 17]; for (let i = from; i <= to; i++) m.push(7, 11, i, 0, 0, 0, 0); m[0] = to - from + 1; return m; };

    for (let i = 1; i <= 50; i++) h.send({ type: 'tx', dev: 0, ep: 0, data: small(i) });
    await sleep(150);
    check(count() === 20, 'txring: 1-byte frames fill the ring by bytes, 20 of 50 on the wire (' + count() + ')');
    mock.pushRx(echoes(1, 10));
    await sleep(150);
    check(count() === 30, 'txring: 10 echoes free 120 bytes, 10 more frames (' + count() + ')');
    mock.pushRx(echoes(11, 30));
    await sleep(150);
    check(count() === 50, 'txring: 20 more echoes, the rest went out (' + count() + ')');
    mock.pushRx(echoes(31, 50));
    await sleep(50);
    mock.txOut.length = 0;

    // 64-byte frames: 72 bytes each, 3 fit in the 240 bytes
    for (let i = 1; i <= 6; i++) h.send({ type: 'tx', dev: 0, ep: 0, data: big(i) });
    await sleep(150);
    check(count() === 3, 'txring: 64-byte frames take 72 bytes, 3 fit (' + count() + ')');
    const m = markers();
    mock.pushRx(echoes(m[0], m[2]));
    await sleep(150);
    check(count() === 6, 'txring: their echoes free the room for the other 3 (' + count() + ')');
    mock.pushRx(echoes(markers()[3], markers()[5]));
    await sleep(50);

    // without echoes: blobs up to 255 frames (the older firmware: at most 64)
    h.send({ type: 'tx_fifo', dev: 0, slots: 0, noEcho: true });
    mock.txOut.length = 0;
    mock.txMaxActive = 0;
    mock.txDelayMs = 30;            // the adapter is slow to take a transfer (NAK): frames pile up behind it
    for (let i = 1; i <= 400; i++) h.send({ type: 'tx', dev: 0, ep: 0, data: small(i) });
    await sleep(300);
    mock.txDelayMs = 0;
    await sleep(100);
    const biggest = Math.max(...mock.txOut.map(t => t.data[1] === 16 ? t.data[0] : 1));
    check(count() === 400 && biggest > 64 && biggest <= 255 && mock.txOut.every(t => t.data.length <= 2047),
          'txring noEcho: all 400 frames, blobs of up to ' + biggest + ' frames (more than 64, at most 255, at most 2047 bytes)');
    check(markers().every(x => x === 0), 'txring noEcho: marker 0');
    check(mock.txMaxActive === 1, 'txring: one blob in flight by default (' + mock.txMaxActive + ')');

    // two transfers in flight: the next blob waits at the host while the adapter takes one; the order on the wire is kept
    h.send({ type: 'tx_fifo', dev: 0, slots: 0, noEcho: true, inflight: 2 });
    mock.txOut.length = 0;
    mock.txMaxActive = 0;
    mock.txDelayMs = 20;
    for (let i = 1; i <= 300; i++) h.send({ type: 'tx', dev: 0, ep: 0, data: small(i) });
    await sleep(300);
    mock.txDelayMs = 0;
    await sleep(100);
    const seq = []; for (const t of mock.txOut) { const d = t.data; if (d[1] === 10) { seq.push(d[8]); continue; } let off = 2; while (off < d.length) { seq.push(d[off + 8]); off += d[off]; } }
    check(mock.txMaxActive === 2 && seq.length === 300 && seq.every((x, i) => x === ((i + 1) & 255)),
          'txring: two transfers in flight, all 300 frames in order (' + mock.txMaxActive + ' at once, ' + seq.length + ' frames)');
    const txq = h.posted.filter(x => x.type === 'txq' && x.dev === 0).pop();
    check(txq && txq.taken >= 400 + 56 && txq.dropped === 0, 'txq: the live counters of the transmit queue reach the page (' + JSON.stringify(txq) + ')');
    await sleep(1100);
    const st = h.posted.filter(x => x.type === 'stats').pop();
    check(st && st.txOutMs >= 30 && st.txErrors === 0, 'txring: the time the adapter held transfers back is counted, not as an error (' + (st && st.txOutMs) + ' ms)');
    h.send({ type: 'tx_fifo', dev: 0, slots: 0, inflight: 0 });
    h.send({ type: 'close', dev: 0 });
    await sleep(50);
}

// Multi-channel adapters: every channel is a slot of its own. In the Elmue protocol a further channel claims its own interface and uses its
// endpoints (CANable 2.5: interfaces 0, 2, 3); in the gs_usb protocol every channel goes through the endpoints of channel 0 and the core
// gives each frame the slot of its channel byte. Closing channel 0 closes the others.
function traceEntries(snap) {
    const dv = new DataView(snap.buf, 0, snap.used);
    const nTable = dv.getUint32(8, true), nTrace = dv.getUint32(12, true), tRec = dv.getUint32(16, true), trRec = dv.getUint32(20, true);
    const base = 80 + nTable * tRec, out = [];
    for (let i = 0; i < nTrace; i++) { const o = base + i * trRec + 8; out.push({ id: dv.getUint32(o, true), echo: dv.getUint8(o + 21), err: dv.getUint8(o + 23), dev: dv.getUint8(o + 26) }); }
    return out;
}

async function testMultiChannel() {
    const vendor = (n, i, o) => ({ interfaceNumber: n, alternate: { interfaceClass: 0xFF, endpoints: [
        { direction: 'in', endpointNumber: i, type: 'bulk', packetSize: 64 }, { direction: 'out', endpointNumber: o, type: 'bulk', packetSize: 64 }] } });
    const dfu = { interfaceNumber: 1, alternate: { interfaceClass: 0xFE, endpoints: [] } };
    const mock = createMockDevice(0x1D50, 0x606F, 'DUAL', null, [vendor(0, 1, 2), dfu, vendor(2, 3, 4)]);
    const h = createHarness(BUILD, SRC, mock, PACKED);
    h.send({ type: 'init', timeOrigin: performance.timeOrigin });
    h.send({ type: 'open', dev: 0, epoch: 1, vid: 0x1D50, pid: 0x606F, serial: 'DUAL' });
    await h.waitFor(m => m.type === 'opened' && m.dev === 0, 3000, 'channel 1 opened', C);
    h.send({ type: 'open', dev: 3, epoch: 1, vid: 0x1D50, pid: 0x606F, serial: 'DUAL', parent: 0, channel: 1 });
    const op = await h.waitFor(m => m.type === 'opened' && m.dev === 3, 3000, 'channel 2 opened', C);
    check(op && mock.claimed.includes(2) && /interface 2/.test(op.eps), 'multi: channel 2 claims interface 2 of the shared device (' + JSON.stringify(mock.claimed) + ', ' + (op && op.eps) + ')');
    check(mock.rxWaiters.every(w => w.ep === 1), 'multi: channel 2 receives nothing before its channel starts');

    // Elmue: channel 2 receives and sends on the endpoints of its interface; its frames carry its slot
    h.send({ type: 'rx', dev: 3, enable: true, ep: 0, size: 2048, elmue: true, ts: false, blobs: true });
    await sleep(50);
    check(mock.rxWaiters.filter(w => w.ep === 3).length === 6, 'multi elmue: six transferIn on endpoint 3');
    h.send({ type: 'tx', dev: 3, ep: 0, data: new Uint8Array([9, 10, 0, 0x33, 0x03, 0, 0, 0, 0xCC]).buffer });
    await sleep(50);
    check(mock.txOut.length === 1 && mock.txOut[0].ep === 4 && mock.txOut[0].data[7] === 1, 'multi elmue: the frame goes to endpoint 4 with a marker of channel 2');
    h.posted.length = 0;
    const fr = [0, 12, 0]; le32(fr, 0x2B2); fr.push(1, 2); fr[0] = fr.length;
    mock.pushRxEp(3, [3, 11, 1, ...fr]);
    let snap = await h.waitFor(m => m.type === 'snapshot', 2000, 'snapshot of channel 2', C);
    let tr = snap ? traceEntries(snap) : [];
    check(tr.length === 2 && tr.every(e => e.dev === 3) && tr[0].echo === 1 && tr[0].id === 0x333 && tr[1].id === 0x2B2, 'multi elmue: echo and frame of channel 2 in its slot ' + JSON.stringify(tr));

    // closing channel 1 closes channel 2
    h.send({ type: 'close', dev: 0 });
    const cl = await h.waitFor(m => m.type === 'closed' && m.dev === 3, 2000, 'channel 2 closed with channel 1', C);
    check(cl && /channel 1/.test(cl.reason) && mock.released.includes(2), 'multi: channel 2 closed with channel 1 (' + (cl && cl.reason) + ')');
    await sleep(50);

    // gs_usb protocol (no interface of its own): channel 2 sends through endpoint 2 with its channel byte, its frames come through
    // channel 1's transfers and are picked out by the channel byte, also while channel 1 is stopped
    const mock2 = createMockDevice(0x1D50, 0x606F, 'LEG2');
    const h2 = createHarness(BUILD, SRC, mock2, PACKED);
    h2.send({ type: 'init', timeOrigin: performance.timeOrigin });
    h2.send({ type: 'open', dev: 0, epoch: 1, vid: 0x1D50, pid: 0x606F, serial: 'LEG2' });
    await h2.waitFor(m => m.type === 'opened' && m.dev === 0, 3000, 'legacy channel 1 opened', C);
    h2.send({ type: 'open', dev: 1, epoch: 1, vid: 0x1D50, pid: 0x606F, serial: 'LEG2', parent: 0, channel: 1 });
    const op2 = await h2.waitFor(m => m.type === 'opened' && m.dev === 1, 3000, 'legacy channel 2 opened', C);
    check(op2 && !mock2.claimed.includes(-1) && mock2.claimed.length === 1, 'multi legacy: channel 2 claims no interface (' + JSON.stringify(mock2.claimed) + ')');
    h2.send({ type: 'rx', dev: 1, enable: true, ep: 0, size: 0, elmue: false, ts: false });
    await sleep(30);
    const gs = (ch, id) => { const b = new Uint8Array(20); const v = new DataView(b.buffer); v.setUint32(0, 0xFFFFFFFF, true); v.setUint32(4, id, true); b[8] = 1; b[9] = ch; b[12] = 0x5A; return b; };
    h2.posted.length = 0;
    mock2.pushRx(gs(1, 0x101));
    mock2.pushRx(gs(0, 0x100));                // channel 1 is stopped: dropped
    mock2.pushRx(gs(2, 0x102));                // no such channel open: dropped
    snap = await h2.waitFor(m => m.type === 'snapshot', 2000, 'legacy snapshot', C);
    await sleep(50);
    tr = [].concat(...h2.posted.filter(m => m.type === 'snapshot').map(traceEntries));
    check(tr.length === 1 && tr[0].dev === 1 && tr[0].id === 0x101, 'multi legacy: only the frame of channel 2 counts, in its slot ' + JSON.stringify(tr));
    const tx2 = new Uint8Array(20); tx2[9] = 1;
    h2.send({ type: 'tx', dev: 1, ep: 0, data: tx2.buffer });
    await sleep(30);
    check(mock2.txOut.length === 1 && mock2.txOut[0].ep === 2 && mock2.txOut[0].data[9] === 1, 'multi legacy: channel 2 sends through endpoint 2');
    h2.send({ type: 'close', dev: 0 });
    await h2.waitFor(m => m.type === 'closed' && m.dev === 1, 2000, 'legacy channel 2 closed with channel 1', C);
}

async function testPcan() {
    const mock = createMockDevice(0x0C72, 0x0012, 'PCAN1');
    const h = createHarness(BUILD, SRC, mock, PACKED);
    const rec = (type, ts, body, total = 16) => { const r = [total & 255, total >> 8, type & 255, type >> 8]; le32(r, ts); le32(r, 0); r.push(...body); while (r.length < total) r.push(0); return r; };
    h.send({ type: 'init', timeOrigin: performance.timeOrigin });
    h.send({ type: 'open', dev: 0, epoch: 1, vid: 0x0C72, pid: 0x0012, serial: 'PCAN1' });
    const opened = await h.waitFor(m => m.type === 'opened', 3000, 'opened', C);
    check(opened && opened.protocol === 1, 'pcan: opened as PEAK');
    h.send({ type: 'rx', dev: 0, enable: true, ep: 0, size: 0 });
    await sleep(30);
    let ts = 5_000_000;
    for (let i = 0; i < 6; i++) {
        const pkt = [...rec(0x0100, ts, [i, 0]), ...rec(0x0004, ts, [0, 0, 0x00, 0x10]), ...(i === 2 ? rec(0x0002, ts, [0x90, 0, 12, 34]) : []),
                     ...(i === 3 ? rec(0x0003, ts, [0x80]) : []), 0, 0, 0, 0];
        mock.pushRx(pkt); ts += 1_000_000; await sleep(40);
    }
    await sleep(100);
    const ev = h.posted.filter(m => m.type === 'events').map(m => m.text).join('');
    check(/U100\n/.test(ev) && /E00000080:0000820000000C22\n/.test(ev) && /S3\n/.test(ev), 'pcan: events ' + JSON.stringify(ev));
    const syncs = h.posted.filter(m => m.type === 'sync');
    check(syncs.length >= 5 && syncs[syncs.length - 1].s[0] === 6 && syncs[syncs.length - 1].s[8] === 1, 'pcan: sync messages from calibration records (' + syncs.length + ')');
    check(!mock.ctrlLog.some(c => c.request === 6), 'pcan: no timestamp request for PEAK');
    check(!!h.posted.filter(m => m.type === 'snapshot').pop(), 'pcan: snapshot with the error frames');
    h.send({ type: 'rx', dev: 0, enable: false });
    h.send({ type: 'close', dev: 0 });
    await sleep(50);
}

(async () => {
    await testGsUsbElmue();
    await testElmueTxBlobs();
    await testElmueLostEchoes();
    await testElmueTxRing();
    await testMultiChannel();
    await testPcan();
    console.log(C.n + ' checks, ' + C.fails + ' failed');
    process.exit(C.fails ? 1 : 0);
})().catch(e => { console.error(e); process.exit(2); });
