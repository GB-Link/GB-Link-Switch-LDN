/**
 * An ESP32 board with the GB-Link Switch LDN firmware, in its 3DS mode: it joins the 3DS's Virtual Console room over local
 * wireless (with the 3DS key it keeps) and stands in for the 3DS's end of a link cable. The page drives that cable over WebSerial:
 *  - startXfer(): the page clocks every transfer, as a Game Boy that is the master (the trade and battle code: pool, online).
 *  - startPico(): the board clocks and the page answers as the GB-Link Pico it stands in for, behind which the emulated game is
 *    the slave (VcEmulatorLink).
 * Events: 'state' {room, session, phase, gen, channel, commId (the room joined, 0 before; null before firmware 2.3.1)}, 'pico' (a GB-Link frame for the stand-in), 'log' (text), 'stats',
 * 'disconnected'.
 */
import { KIND, VC, GB_START_FLAG, FrameDecoder, buildFrame } from './VcWire.js?v=108';
import { setTimer, clearTimer } from './Timers.js?v=108';

// Native USB Serial/JTAG (C6, S3, C3), then dev-board USB-UART bridges (CP210x, CH34x, FTDI).
export const ESP_FILTERS = [
    { usbVendorId: 0x303a },
    { usbVendorId: 0x10c4 },
    { usbVendorId: 0x1a86 },
    { usbVendorId: 0x0403 },
];
const NATIVE_VENDOR_ID = 0x303a;
// Behind a USB-UART bridge the console runs at 921600; native USB ignores the rate.
const UART_BAUD = 921600;
const HANDSHAKE_ATTEMPTS = 6;
const MODE_RESTART_MS = 1500;
const REPLY_TIMEOUT_MS = 1000;
// The board stops the wrapper of a page that has said nothing for 10 s.
const HEARTBEAT_MS = 3000;

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function portInfo(port) {
    try { return port?.getInfo?.() ?? {}; } catch { return {}; }
}

function boardError(code, message) {
    return Object.assign(new Error(message), { code });
}

export class VcBoard extends EventTarget {
    constructor() {
        super();
        this.port = null;
        this.reader = null;
        this.writer = null;
        this.decoder = new FrameDecoder();
        this.session = 0;
        this.request = 0;
        this.pending = null;
        this.queue = Promise.resolve();
        this.seq = 0;
        this.replyWaiters = new Map();
        this.attached = false;
        this.readEnded = false;
        this.hello = '';
        this.info = null;
        this.mode = null;
        this.state = null;
        this.started = false;
        this._heartbeat = null;
    }

    static available() {
        return typeof navigator !== 'undefined' && Boolean(navigator.serial);
    }

    static requestPort() {
        return navigator.serial.requestPort({ filters: ESP_FILTERS });
    }

    get isNative() {
        return portInfo(this.port).usbVendorId === NATIVE_VENDOR_ID;
    }

    /** Opens the board, puts it in its 3DS mode (it restarts for that) and checks it can be driven from here. */
    async open(port) {
        await this._openPort(port);
        await this.attach();
        if (this.mode !== 'UDS') {
            await this.command('LDN_MODE UDS', 1500);
            this.attached = false;
            await sleep(MODE_RESTART_MS);
            if (this.readEnded) await this._reopen(port);
            await this.attach();
            if (this.mode !== 'UDS') {
                throw boardError('no-3ds-mode', 'This board\'s firmware has no 3DS mode. Update it on the Switch page, then connect again.');
            }
        }
        if (!/(^|,)vc-host(,|$)/.test(this.hello.split(' ')[3] ?? '')) {
            throw boardError('old-firmware', 'This board\'s firmware is too old for the 3DS here. Update it on the Switch page, then connect again.');
        }
    }

    async _openPort(port) {
        const native = portInfo(port).usbVendorId === NATIVE_VENDOR_ID;
        await port.open({ baudRate: native ? 115200 : UART_BAUD, bufferSize: 65536 });
        this.port = port;
        this.writer = port.writable.getWriter();
        this.reader = port.readable.getReader();
        this.readEnded = false;
        this._readLoop();
        // DTR and RTS are the dev board's reset and boot lines, and the operating system raises both as the port opens. Let go of
        // both so the chip runs: native USB takes them in one request, a USB-UART bridge one at a time, RTS first.
        try {
            if (native) await port.setSignals({ dataTerminalReady: false, requestToSend: false });
            else {
                await port.setSignals({ requestToSend: false });
                await port.setSignals({ dataTerminalReady: false });
            }
        } catch (_) {}
    }

    // A board that went away while restarting comes back as the same port, or as a new one with the same permission.
    async _reopen(previous) {
        const wanted = portInfo(previous);
        await this._closePort();
        for (let attempt = 0; attempt < 12; attempt++) {
            await sleep(attempt === 0 ? 300 : 700);
            let ports = [];
            try { ports = await navigator.serial.getPorts(); } catch (_) {}
            ports = ports.filter((p) => {
                const info = portInfo(p);
                return info.usbVendorId === wanted.usbVendorId && info.usbProductId === wanted.usbProductId;
            });
            if (ports.includes(previous)) ports = [previous, ...ports.filter((p) => p !== previous)];
            for (const port of ports) {
                try {
                    await this._openPort(port);
                    return;
                } catch (_) {
                    await this._closePort();
                }
            }
        }
        throw boardError('port-lost', 'The board did not come back after switching to its 3DS mode. Unplug it, plug it back in and connect again.');
    }

    /** Binary mode, a session of our own, and what the board is. Retried while the chip boots. */
    async attach() {
        this.attached = false;
        let hello = null;
        for (let attempt = 0; attempt < HANDSHAKE_ATTEMPTS && !hello; attempt++) {
            if (this.readEnded) throw boardError('port-lost', 'The board\'s port closed.');
            this.decoder = new FrameDecoder();
            await this._write(new TextEncoder().encode('\nLDN_BINARY\n\0'));
            await sleep(attempt === 0 ? 150 : 500);
            const lines = await this.command('LDN_HELLO', 700, true);
            hello = lines.find((line) => line.startsWith('LDN_HELLO')) ?? null;
        }
        if (!hello) throw boardError('no-firmware', 'No GB-Link firmware answered on this port.');
        this.hello = hello;
        this.session = ((Date.now() & 0x7fffffff) | 1) >>> 0;
        await this.command(`LDN_BEGIN ${this.session.toString(16).padStart(8, '0')}`, 2000, true);
        const info = await this.command('LDN_INFO', 2000, true);
        const match = info.find((l) => l.startsWith('LDN_INFO '))?.match(/^LDN_INFO (\S+) (\S+) chip=(\S+) transport=(.+)$/);
        this.info = match ? { name: match[1], version: match[2], chip: match[3], transport: match[4] } : null;
        this.mode = info.map((l) => l.match(/^LDN_MODE (\S+)/)).find(Boolean)?.[1]?.toUpperCase() ?? null;
        this.attached = true;
    }

    async _readLoop() {
        const reader = this.reader;
        try {
            while (reader === this.reader) {
                const { value, done } = await reader.read();
                if (done) break;
                if (!value || !value.length) continue;
                for (const frame of this.decoder.push(value)) {
                    try { this._onFrame(frame); }
                    catch (error) { this._emit('log', `page: ${error?.message ?? error}`); }
                }
            }
        } catch (_) {
            // The port went away, or close() cancelled the read.
        }
        if (reader !== this.reader) return;
        this.readEnded = true;
        this._failWaiters(new Error('The board was disconnected'));
        this.dispatchEvent(new Event('disconnected'));
    }

    _onFrame(frame) {
        if (frame.kind === KIND.VC_OUT) {
            this._onMessage(frame.payload);
            return;
        }
        if (frame.kind !== KIND.RESPONSE && frame.kind !== KIND.EVENT) return;
        const text = new TextDecoder().decode(frame.payload).trim();
        const pending = this.pending;
        if (pending && frame.request === pending.request) {
            if (text === 'LDN_DONE') {
                clearTimeout(pending.timer);
                this.pending = null;
                pending.resolve(pending.lines);
            } else {
                pending.lines.push(text);
            }
            return;
        }
        if (text && text !== 'LDN_DONE') this._emit('log', text);
    }

    _onMessage(message) {
        if (message.length < 2) return;
        const type = message[0];
        const seq = message[1];
        const body = message.subarray(2);
        switch (type) {
            case VC.GB_REPLY:
            case VC.GB_PEEKED:
            case VC.STATUS: {
                const waiter = this.replyWaiters.get(seq);
                if (waiter && waiter.type === type) {
                    this.replyWaiters.delete(seq);
                    clearTimeout(waiter.timer);
                    waiter.resolve(body);
                }
                break;
            }
            case VC.GB_PICO_OUT:
                this._emit('pico', body);
                break;
            case VC.GB_STATE:
                if (body.length >= 5) {
                    const commId = body.length >= 9 ? new DataView(body.buffer, body.byteOffset + 5, 4).getUint32(0, true) : null;
                    this.state = { room: body[0], session: body[1], phase: body[2], gen: body[3], channel: body[4], commId };
                    this._emit('state', this.state);
                }
                break;
            case VC.GB_STATS: {
                const view = new DataView(body.buffer, body.byteOffset, body.byteLength);
                const values = [];
                for (let i = 0; i + 4 <= body.length; i += 4) values.push(view.getUint32(i, true));
                this._emit('stats', values);
                break;
            }
            case VC.LOG:
                this._emit('log', `board: ${new TextDecoder().decode(body)}`);
                break;
        }
    }

    _emit(type, detail) {
        this.dispatchEvent(new CustomEvent(type, { detail }));
    }

    _failWaiters(error) {
        for (const waiter of this.replyWaiters.values()) {
            clearTimeout(waiter.timer);
            waiter.reject(error);
        }
        this.replyWaiters.clear();
        if (this.pending) {
            clearTimeout(this.pending.timer);
            this.pending.resolve(this.pending.lines);
            this.pending = null;
        }
    }

    _write(bytes) {
        if (!this.writer) return Promise.reject(new Error('The board is not connected'));
        return this.writer.write(bytes);
    }

    /** One text command at a time; resolves with its reply lines, or what came before the timeout. */
    command(text, timeoutMs = 2000, handshake = false) {
        const run = () => new Promise((resolve, reject) => {
            if (!this.writer) { reject(new Error('The board is not connected')); return; }
            if (!this.attached && !handshake) { reject(new Error('The board is restarting')); return; }
            const request = (this.request = (this.request % 0x7fffffff) + 1);
            const entry = { request, lines: [], resolve, timer: null };
            entry.timer = setTimeout(() => {
                if (this.pending === entry) this.pending = null;
                resolve(entry.lines);
            }, timeoutMs);
            this.pending = entry;
            this._write(buildFrame(KIND.COMMAND, request, this.session, new TextEncoder().encode(text)))
                .catch((error) => { clearTimeout(entry.timer); if (this.pending === entry) this.pending = null; reject(error); });
        });
        const result = this.queue.then(run, run);
        this.queue = result.catch(() => {});
        return result;
    }

    /** Whether the board holds a 3DS key (only its presence can be asked; it is never read back). */
    async hasKey() {
        const lines = await this.command('LDN_KEYS');
        const line = lines.find((l) => l.startsWith('LDN_KEYS '));
        return Boolean(line && /\bslot0x2DKeyN=1\b/.test(line));
    }

    /** Stores the 3DS key (32 hex digits) on the board, which keeps it in flash. True when the board took it. */
    async storeKey(hex) {
        const lines = await this.command(`LDN_KEY slot0x2DKeyN ${hex}`, 3000);
        return lines.includes('LDN_KEY_OK slot0x2DKeyN');
    }

    // ==================== The wrapper ====================

    _send(type, payload = new Uint8Array(0)) {
        const seq = (this.seq = (this.seq % 255) + 1);
        const message = new Uint8Array(2 + payload.length);
        message[0] = type;
        message[1] = seq;
        message.set(payload, 2);
        return { seq, sent: this._write(buildFrame(KIND.VC_IN, 0, this.session, message)) };
    }

    _request(type, replyType, payload, timeoutMs = REPLY_TIMEOUT_MS) {
        return new Promise((resolve, reject) => {
            const { seq, sent } = this._send(type, payload);
            const timer = setTimeout(() => {
                this.replyWaiters.delete(seq);
                reject(Object.assign(new Error('The board did not answer'), { isTimeout: true }));
            }, timeoutMs);
            this.replyWaiters.set(seq, { type: replyType, resolve, reject, timer });
            sent.catch((error) => {
                clearTimeout(timer);
                this.replyWaiters.delete(seq);
                reject(error);
            });
        });
    }

    async _start(flags, title, name) {
        const payload = new Uint8Array(1 + 16 + 20);
        payload[0] = flags;
        const titleBytes = new TextEncoder().encode(title || '').subarray(0, 16);
        payload.set(titleBytes, 1);
        const units = Array.from(name || 'GB-Link').slice(0, 10);
        units.forEach((ch, i) => {
            const code = ch.charCodeAt(0);
            payload[17 + 2 * i] = code & 0xff;
            payload[18 + 2 * i] = code >> 8;
        });
        const reply = await this._request(VC.GB_START, VC.STATUS, payload, 3000);
        const result = new DataView(reply.buffer, reply.byteOffset, reply.byteLength).getInt32(1, true);
        if (result !== 0) {
            // ESP_ERR_NOT_FOUND: no 3DS key stored; ESP_ERR_NOT_SUPPORTED: not a Gen 1 or 2 Pokémon game
            if (result === 0x105) throw boardError('no-key', 'The board has no 3DS key yet.');
            if (result === 0x106) throw boardError('not-pokemon', 'The board does not know this game.');
            throw boardError('start-failed', `The board could not start the link (error ${result}).`);
        }
        this.started = true;
        this.state = null;
        clearTimer(this._heartbeat);
        // On the worker's clock: in a hidden tab the page's own would let the board's 10 s pass
        this._heartbeat = setTimer(() => { this._send(VC.PING).sent.catch(() => {}); }, HEARTBEAT_MS, { repeat: true });
    }

    /**
     * The page is the cable's master. `title`: a cartridge header title the board knows (POKEMON RED, POKEMON_GLD, PM_CRYSTAL...),
     * which tells it the generation. No title: the 3DS's room the board joins tells it, in a 'state' event (firmware 2.3.1 on).
     * `name`: what the 3DS sees as the player's name.
     */
    startXfer({ title = '', name, log = false }) {
        const flags = GB_START_FLAG.SELF_PACED | (title ? 0 : GB_START_FLAG.DETECT) | (log ? GB_START_FLAG.LOG : 0);
        return this._start(flags, title, name);
    }

    /** The board clocks the cable; the page answers as its GB-Link Pico ('pico' events in, sendPico out). No title: detected. */
    startPico({ title = '', name, log = false }) {
        const flags = GB_START_FLAG.PICO | (title ? 0 : GB_START_FLAG.DETECT) | (log ? GB_START_FLAG.LOG : 0);
        return this._start(flags, title, name);
    }

    /** One transfer the page clocked: resolves with the byte the 3DS's end shifted back and the wire's phase. */
    async xfer(byte) {
        const reply = await this._request(VC.GB_XFER, VC.GB_REPLY, Uint8Array.of(byte & 0xff));
        return { byte: reply[0], phase: reply[1] };
    }

    /**
     * The 3DS's next unit, between the page's own transfers: { result (PEEK), unit }. A unit in `high`'s range, or a block's FD, is
     * left for the sync or block that takes it; with `answer` any other is answered so that the 3DS's game goes on.
     */
    async peek(high, answer = true) {
        const reply = await this._request(VC.GB_PEEK, VC.GB_PEEKED, Uint8Array.of(high & 0xff, answer ? 1 : 0));
        return { result: reply[0], unit: reply[1] };
    }

    sendPico(frame) {
        return this._send(VC.GB_PICO, frame).sent;
    }

    async stop() {
        clearTimer(this._heartbeat);
        this._heartbeat = null;
        if (!this.started) return;
        this.started = false;
        try { await this._request(VC.GB_STOP, VC.STATUS, new Uint8Array(0), 1500); } catch (_) {}
    }

    async _closePort() {
        const { port, reader, writer } = this;
        this.port = null;
        this.reader = null;
        this.writer = null;
        this.attached = false;
        try { await reader?.cancel(); } catch (_) {}
        try { reader?.releaseLock(); } catch (_) {}
        try { writer?.releaseLock(); } catch (_) {}
        try { await port?.close(); } catch (_) {}
    }

    async close() {
        await this.stop();
        this._failWaiters(new Error('The board was disconnected'));
        await this._closePort();
    }
}
