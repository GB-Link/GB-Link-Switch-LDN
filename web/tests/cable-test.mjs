// The page's side of the GB-Link cable mode (web/js/cable/cable.js) against a stand-in for the
// adapter running firmware 3.0.0: mode 0x01 with the game at seat 1 of two, on simulated time.
// No hardware: node web/tests/cable-test.mjs
//
// The stand-in follows the firmware's LinkModule, UsbSection and usbLinkCommand: status codes,
// the handshake order, one queue of 200 commands per other seat, one command played per
// packet (zeros when none is queued), and the game's commands reported three packets at a
// time, all-zero batches left out and repeated 0xCAFE/0x11 commands blanked.

import { GB_CHANNEL } from '../js/wire.js';

// ---- simulated time, for the page's timers and performance.now()

let now = 0;
let nextId = 1;
const timers = new Map();
let random = 1;
const rand = () => ((random = (Math.imul(random, 1103515245) + 12345) >>> 0) / 4294967296);
const cleared = new Set();
globalThis.setTimeout = (work, ms = 0) => { const id = nextId++; timers.set(id, { at: now + ms, work }); return id; };
globalThis.clearTimeout = (id) => timers.delete(id);
// Browser intervals run late now and then
globalThis.setInterval = (work, ms = 0) => {
    const id = nextId++;
    const tick = () => {
        if (cleared.has(id)) return;
        timers.set(id, { at: now + ms + rand() * 4, work: tick });
        work();
    };
    timers.set(id, { at: now + ms, work: tick });
    return id;
};
globalThis.clearInterval = (id) => { cleared.add(id); timers.delete(id); };
Object.defineProperty(globalThis, 'performance', { value: { now: () => now }, configurable: true });

function runUntil(end, stop = () => false) {
    while (!stop()) {
        let first = null;
        for (const [id, timer] of timers) if (!first || timer.at < first[1].at) first = [id, timer];
        if (!first || first[1].at > end) break;
        timers.delete(first[0]);
        now = Math.max(now, first[1].at);
        first[1].work();
    }
    if (!stop()) now = Math.max(now, end);
}

const { CableLink, PACKET_MS } = await import('../js/cable/cable.js');

let failures = 0, checks = 0;
function check(ok, what) {
    checks++;
    if (!ok) { failures++; console.log('FAIL', what); }
}

// ---- the adapter

const STATUS = { AWAIT_PLAYER_SETTINGS: 0xff02, HANDSHAKE_RECEIVED: 0xff03, LINK_CONNECTED: 0xff05, RECONNECTING: 0xff06, CLOSED: 0xff07, DEVICE_READY: 0xff08 };
const HANDSHAKE = { SLAVE: 0xb9a0, MASTER: 0x8fff };
const READY_CLOSE_LINK = 0x5fff;
const SEND_HELD_KEYS = 0xcafe;
const KEY_EMPTY = 0x11;
const KEY_EXIT_ROOM = 0x17;
const QUEUE = 200;
const HANDSHAKE_MS = (29868 + 978) * 0.5425 / 1000;
const ZERO = new Array(8).fill(0);

class FakeAdapter {
    // packetMs: the adapter's packet period. game(): the game's command for the next packet,
    // or null for none.
    constructor({ packetMs, game }) {
        this.packetMs = packetMs;
        this.game = game;
        this.onFrame = null;
        this.mode = null;
        this.sent = [];          // every command the page sent, with its time
        this.played = [];        // the page's commands as the game got them, one per packet
        this.queue = [];
        this.maxQueue = 0;
        this.dropped = 0;
        this.misrouted = 0;
        this.connects = 0;
        this.timer = null;
        this.lanes = {};
        this.gameReady = true;   // the game sends its slave handshake
        this.handshake = 'disabled';
    }

    // USB latency. Each direction keeps its order: the page chains its transfers, and the
    // adapter's endpoints each deliver in order.
    later(lane, work) {
        const at = Math.max(this.lanes[lane] ?? 0, now + 0.5 + rand() * 2);
        this.lanes[lane] = at;
        setTimeout(work, at - now);
    }

    toPage(channel, payload) {
        this.later(`in${channel}`, () => this.onFrame?.(channel, payload));
    }

    status(code) { this.toPage(GB_CHANNEL.STATUS, Uint8Array.of(code & 0xff, code >> 8)); }

    sendCommand(bytes) {
        bytes = Array.from(bytes);
        this.sent.push({ at: now, bytes });
        this.later('out', () => this.command(bytes));
        return Promise.resolve();
    }

    setMode(mode) { return this.sendCommand([0x00, mode]); }

    leaveMode() { return this.sendCommand([0x01]); }

    sendData(payload) {
        const copy = Uint8Array.from(payload);
        this.later('out', () => this.data(copy));
        return Promise.resolve();
    }

    command(bytes) {
        switch (bytes[0]) {
            case 0x00:
                if (bytes[1] !== 0x01) return;
                this.mode = 'await';
                this.status(STATUS.DEVICE_READY);
                this.status(STATUS.AWAIT_PLAYER_SETTINGS);
                break;
            case 0x01:
                this.end();
                this.mode = null;
                break;
            case 0x10:
                if (this.mode !== 'await') return;
                if (bytes.length < 3 || bytes[1] < 2 || bytes[1] > 4 || bytes[2] >= bytes[1]) return;
                this.settings = bytes.slice(1, 3);
                this.section();
                break;
            case 0x12:
                if (this.mode === 'handshake') this.handshake = 'enabled';
                break;
            case 0x13:
                // Before 0x12 the firmware waits for its own slave handshake for good
                if (this.mode === 'handshake') {
                    if (this.handshake !== 'enabled') this.stuck = true;
                    this.handshake = 'connect';
                }
                break;
        }
    }

    // A new link section: handshake transfers until the game and the page are both up.
    section() {
        this.mode = 'handshake';
        this.handshake = 'disabled';
        this.received = false;
        this.queue = [];
        this.batch = [];
        this.streak = 0;
        this.gameClosing = false;
        this.pageClosing = false;
        this.exiting = false;
        this.current = null;
        clearInterval(this.timer);
        this.timer = null;
        const step = () => {
            if (this.mode !== 'handshake') return;
            if (this.gameReady && !this.received) {
                this.received = true;
                this.status(STATUS.HANDSHAKE_RECEIVED);
            }
            if (this.received && this.handshake === 'connect' && !this.stuck) {
                this.mode = 'linked';
                this.connects++;
                this.status(STATUS.LINK_CONNECTED);
                this.timer = setTimeout(() => this.packet(), this.packetMs);
                return;
            }
            this.timer = setTimeout(step, HANDSHAKE_MS);
        };
        this.timer = setTimeout(step, HANDSHAKE_MS);
    }

    data(payload) {
        for (let at = 0; at + 17 <= payload.length; at += 17) {
            if (payload[at] !== 0) { this.misrouted++; continue; }
            if (this.mode !== 'linked' && this.mode !== 'handshake') continue;
            if (this.queue.length >= QUEUE) { this.dropped++; continue; }
            const words = [];
            for (let i = 0; i < 8; i++) words.push(payload[at + 1 + i * 2] | (payload[at + 2 + i * 2] << 8));
            this.queue.push(words);
            this.maxQueue = Math.max(this.maxQueue, this.queue.length);
        }
    }

    packet() {
        if (this.mode !== 'linked') return;
        const sent = this.current ?? ZERO;
        const received = this.game() ?? ZERO;
        this.played.push(sent);
        this.report(received);
        if (received[0] === SEND_HELD_KEYS && received[1] === KEY_EXIT_ROOM) this.exiting = true;
        if (sent[0] === SEND_HELD_KEYS && sent[1] === KEY_EXIT_ROOM) this.exiting = true;
        if (received[0] === READY_CLOSE_LINK) this.gameClosing = true;
        if (sent[0] === READY_CLOSE_LINK) this.pageClosing = true;
        if (this.gameClosing && this.pageClosing) {
            this.flush();
            if (this.exiting) {
                this.mode = null;
                this.status(STATUS.CLOSED);
            } else {
                this.mode = 'reconnecting';
                this.status(STATUS.RECONNECTING);
                setTimeout(() => this.section(), 400);
            }
            return;
        }
        this.current = this.queue.shift() ?? null;
        this.timer = setTimeout(() => this.packet(), this.packetMs);
    }

    report(words) {
        const window = Uint8Array.from([1, ...words.flatMap((word) => [word & 0xff, word >> 8])]);
        if (words[0] === SEND_HELD_KEYS && words[1] === KEY_EMPTY) {
            if (++this.streak > 1) window.fill(0, 1, 5);
        } else {
            this.streak = 0;
        }
        this.batch.push(window);
        if (this.batch.length === 3) this.flush();
    }

    flush() {
        if (!this.batch.length) return;
        const out = new Uint8Array(51);
        this.batch.forEach((window, i) => out.set(window, i * 17));
        this.batch = [];
        if (out.some((byte, i) => i % 17 !== 0 && byte)) this.toPage(GB_CHANNEL.DATA, out);
    }

    end() {
        clearTimeout(this.timer);
        this.timer = null;
    }
}

// ---- the page's commands, numbered, and the game's

function pageSide({ every = 1 } = {}) {
    let count = 0, calls = 0;
    const script = [];
    return {
        made: [],
        script,
        nextCommand() {
            if (script.length) return script.shift();
            if (calls++ % every) return null;
            const words = [0x2fff, ++count, 0x1234, 0, 0, 0, 0, 0];
            this.made.push(words);
            return words;
        },
    };
}

const same = (a, b) => a.length === b.length && a.every((word, i) => word === b[i]);

// One link: the handshake, then numbered commands both ways for `seconds`.
async function steady({ packetMs, seconds, every = 1, label }) {
    now = 0;
    timers.clear();
    const page = pageSide({ every });
    let gameCount = 0;
    const gameSent = [];
    const adapter = new FakeAdapter({
        packetMs,
        game: () => {
            const n = gameSent.length;
            const words = n % 5 === 4 ? null : n % 7 < 3 ? [SEND_HELD_KEYS, KEY_EMPTY, 0, 0, 0, 0, 0, 0] : [0x2fff, ++gameCount, 0x5678, 0, 0, 0, 0, 0];
            gameSent.push(words);
            return words;
        },
    });
    const got = [];
    let resets = 0;
    const link = new CableLink(adapter, {
        gameCommand: (words) => got.push(words),
        nextCommand: () => page.nextCommand(),
        reset: () => resets++,
    });
    link.start();
    runUntil(2000, () => link.connected);
    const settings = adapter.sent.find((c) => c.bytes[0] === 0x10);
    const enable = adapter.sent.find((c) => c.bytes[0] === 0x12);
    const connect = adapter.sent.find((c) => c.bytes[0] === 0x13);
    check(adapter.sent[0] && same(adapter.sent[0].bytes, [0x00, 0x01]), `${label}: enters the cable mode`);
    check(settings && same(settings.bytes, [0x10, 2, 1]), `${label}: two players, the game at seat 1 (${settings?.bytes})`);
    check(enable && connect && connect.at - enable.at >= 150, `${label}: StartHandshake, then ConnectLink 150 ms later`);
    check(link.connected && !adapter.stuck && resets === 1, `${label}: linked (${link.connected}, resets ${resets})`);

    runUntil(now + seconds * 1000);
    await link.stop();
    check(adapter.sent.at(-1)?.bytes[0] === 0x01, `${label}: stop leaves the mode`);
    const played = adapter.played.filter((words) => words.some(Boolean));
    const inOrder = played.every((words, i) => same(words, page.made[i]));
    check(inOrder && played.length >= page.made.length - 8, `${label}: the page's commands reach the game in order (${played.length} of ${page.made.length})`);
    check(played.length >= 0.9 * adapter.played.length / every, `${label}: the page keeps up with the adapter (${played.length} commands in ${adapter.played.length} packets)`);
    check(adapter.dropped === 0 && adapter.misrouted === 0, `${label}: none dropped or sent to another seat`);
    check(adapter.maxQueue <= 6, `${label}: at most 6 commands queued in the adapter (${adapter.maxQueue})`);
    const expected = [];
    let streak = 0;
    for (const words of gameSent) {
        if (!words) { streak = 0; continue; }
        const empty = words[0] === SEND_HELD_KEYS && words[1] === KEY_EMPTY;
        streak = empty ? streak + 1 : 0;
        if (!(empty && streak > 1)) expected.push(words);
    }
    const tail = gameSent.length % 3;
    const delivered = got.length;
    check(got.every((words, i) => same(words, expected[i])) && delivered >= expected.length - tail - 3, `${label}: the game's commands reach the page in order (${delivered} of ${expected.length})`);
    const zeros = adapter.played.length - played.length;
    console.log(`${label}: ${adapter.played.length} packets, ${zeros} without a command, adapter queue at most ${adapter.maxQueue}`);
    return { adapter, page, got };
}

// The adapter's period from its PIO program is about 16.4-16.6 ms; the page counts 17.
for (const packetMs of [16.4, 16.5, 16.6, 1000 / 59.7275, PACKET_MS]) {
    await steady({ packetMs, seconds: 600, label: `${packetMs.toFixed(2)} ms packets` });
}
await steady({ packetMs: 16.5, seconds: 60, every: 3, label: 'a command every third packet' });

// ---- the game closes its link and opens it again, then leaves the room

{
    now = 0;
    timers.clear();
    const page = pageSide();
    let closing = false, exit = false;
    const adapter = new FakeAdapter({
        packetMs: 16.5,
        game: () => (exit ? [SEND_HELD_KEYS, KEY_EXIT_ROOM, 0, 0, 0, 0, 0, 0] : closing ? [READY_CLOSE_LINK, 0, 0, 0, 0, 0, 0, 0] : null),
    });
    const states = [];
    let resets = 0;
    const link = new CableLink(adapter, {
        gameCommand: () => {},
        nextCommand: () => page.nextCommand(),
        reset: () => resets++,
    });
    link.onState = (connected) => states.push(connected);
    link.start();
    runUntil(3000);
    check(link.connected, 'reopen: linked');

    closing = true;
    page.script.push([READY_CLOSE_LINK, 0, 0, 0, 0, 0, 0, 0]);
    runUntil(now + 1000, () => !link.connected);
    check(!link.connected && adapter.mode !== 'linked', 'reopen: both ready to close, the link closes');
    closing = false;
    runUntil(now + 3000);
    check(link.connected && adapter.connects === 2 && resets === 2, `reopen: the next link opens without a new mode (${adapter.connects} links)`);
    check(adapter.sent.filter((c) => c.bytes[0] === 0x00).length === 1, 'reopen: the mode is entered once');

    exit = true;
    page.script.push([SEND_HELD_KEYS, KEY_EXIT_ROOM, 0, 0, 0, 0, 0, 0]);
    runUntil(now + 500);
    exit = false;
    closing = true;
    page.script.push([READY_CLOSE_LINK, 0, 0, 0, 0, 0, 0, 0]);
    runUntil(now + 1000, () => !link.connected);
    closing = false;
    runUntil(now + 3000);
    const modes = adapter.sent.filter((c) => c.bytes[0] === 0x00);
    check(modes.length === 2, `leave: after the room, the mode is entered again (${modes.length})`);
    check(adapter.sent.filter((c) => c.bytes[0] === 0x10).length === 2, 'leave: the player settings are sent again');
    check(link.connected && adapter.connects === 3, `leave: the next visit links (${adapter.connects} links)`);
    check(states.join() === 'true,false,true,false,true', `leave: connection changes ${states.join()}`);
    await link.stop();
}

// ---- reports from the adapter that are not the game's

{
    now = 0;
    timers.clear();
    const got = [];
    const adapter = new FakeAdapter({ packetMs: 16.5, game: () => null });
    const link = new CableLink(adapter, { gameCommand: (words) => got.push(words), nextCommand: () => null, reset: () => {} });
    link.start();
    const window = (seat, first) => [seat, first & 0xff, first >> 8, ...new Array(14).fill(0)];
    link.onFrame(GB_CHANNEL.DATA, Uint8Array.from([...window(1, 0x1111), ...window(0, 0), ...window(0, 0)]));
    link.onFrame(GB_CHANNEL.DATA, Uint8Array.from([...window(0, 0x2222), ...window(1, 0x3333), ...window(0, 0)]));
    link.onFrame(GB_CHANNEL.DATA, Uint8Array.of(0x0f, 3, 0, 0, 0));
    check(got.length === 2 && got[0][0] === 0x1111 && got[1][0] === 0x3333, `only the game's seat counts (${got.map((w) => w[0].toString(16))})`);
    await link.stop();
}

console.log(failures ? `${failures} of ${checks} checks failed` : `all ${checks} checks passed`);
process.exit(failures ? 1 : 0);
