/**
 * A Game Boy Pokémon game's own link routines, as the clocking side of the cable runs them (Gen 1 and 2 share them). The ESP32
 * board's 3DS wire stands in for the 3DS's game as the other Game Boy and expects the bytes, counts and pace of a real game here:
 * the trade and battle code reaches the 3DS through these, and a phase that runs them differently loses the 3DS.
 *
 * The cable's lag is kept: a game sets the byte for its next transfer, and the serial interrupt loads it into the shift register
 * once the transfer before has finished, so every byte goes out one transfer after it was set.
 */

import { sleep } from './Timers.js?v=108';

const FRAME_MS = 1000 * 70224 / 4194304;
// After its blocks a game draws the trade screen or starts the battle before it syncs again; the board takes such a pause for the
// end of the blocks
const AFTER_BLOCKS_MS = 1000;
// The other game's side of a sync outlasts ours: a Virtual Console game goes on sending its value for 26 frames after it has ours
// (WaitLinkTransfer), and takes any value in the range that comes meanwhile as the last word of this sync. Ours stops 10 frames after
// it has theirs. The next sync, or a look at the other game's next value, waits until those frames are over.
const SYNC_TAIL_MS = 26 * FRAME_MS;
const NO_DATA = 0xFE;
const PREAMBLE = 0xFD;
// How often the board is asked for the other game's waiting unit: once it has answered one, the next comes at the other game's pace
const PEEK_MS = 50;
const PEEK_AGAIN_MS = 5;
// What the board found (VcWire.js PEEK, uds-wire.h enum UDSWirePeek)
const LEFT = 0;
const ANSWERED = 1;
const WAITING = 2;


export class VcGame {
    /**
     * exchange(byte) => Promise<reply>: one transfer on the cable.
     * stopped() => true once the session is over: every routine then returns at its next transfer.
     * look(high, answer) => Promise<{result, unit}>: the board's look at the other game's next unit (VcBoard.peek).
     */
    constructor(exchange, { stopped = () => false, look = null } = {}) {
        this.exchange = exchange;
        this.stopped = stopped;
        this.lookUnit = look;
        this.shift = NO_DATA;      // what the next transfer shifts out (rSB)
        this.received = 0x00;      // the last byte received (hSerialReceive)
        this.lastAt = 0;
        this.syncEndAt = 0;
        this.afterBlocks = false;
    }

    _check() {
        if (this.stopped()) throw Object.assign(new Error('Stopped'), { isStop: true });
    }

    /** One transfer: the byte set before goes out now, `next` goes out with the next one. */
    async transfer(next) {
        this._check();
        const reply = await this.exchange(this.shift);
        this.shift = next & 0xFF;
        this.received = reply;
        this.lastAt = performance.now();
        return reply;
    }

    /** Waits for the next frame (DelayFrame): a game's syncs and menus send at most one byte a frame. */
    async frame() {
        const wait = this.lastAt + FRAME_MS - performance.now();
        if (wait > 0) await sleep(wait);
        this._check();
    }

    async frames(n) {
        for (let i = 0; i < n; i++) await this.frame();
    }

    /** Waits until the other game's side of the last sync is over (SYNC_TAIL_MS). */
    async afterSync() {
        const wait = this.syncEndAt + SYNC_TAIL_MS - performance.now();
        if (wait > 0) await sleep(wait);
        this._check();
    }

    /** No transfers for `ms` since the last one: a game's screen changes and its player's walks, which the board goes by. */
    async pause(ms) {
        const wait = this.lastAt + ms - performance.now();
        if (wait > 0) await sleep(wait);
        this._check();
    }

    /** Serial_ExchangeByte with other interrupts on (menus): an FE reply means no data, and the same byte goes again a frame later. */
    async exchangeByte(byte) {
        for (;;) {
            const reply = await this.transfer(byte);
            if (reply !== NO_DATA) return reply;
            await this.frame();
        }
    }

    /**
     * The receptionist's "connecting": the clocking side offers 01 every frame until the other side's 02 comes back. The wire
     * answers FF until the 3DS's session is up. Then the bytes that follow the handshake.
     */
    async role() {
        // These go to the shift register directly, without the lag
        for (;;) {
            this.shift = 0x01;
            const reply = await this.transfer(0x01);
            if (reply === 0x02) break;
            await this.frame();
        }
        this.shift = 0x00;
        for (let i = 0; i < 3; i++) {
            await this.frame();
            await this.transfer(0x00);
        }
    }

    /**
     * Serial_SyncAndExchangeNybble (LinkTransfer and LinkDataReceived): `high | ours` every frame until a reply in `high`'s range
     * has been seen (in the transfer after it), ten more, then ten 00. Returns the other side's nybble.
     */
    async syncNybble(high, ours) {
        if (this.afterBlocks) {
            this.afterBlocks = false;
            await this.pause(AFTER_BLOCKS_MS);
        }
        await this.afterSync();
        const value = high | (ours & 0x0F);
        let theirs = null;
        const look = () => {
            if ((this.received & 0xF0) === high) {
                theirs = this.received & 0x0F;
                this.received = 0x00;
            }
        };
        this.received = 0x00;
        for (;;) {
            look();
            await this.transfer(value);
            look();
            if (theirs !== null) break;
            await this.frame();
        }
        for (let i = 0; i < 10; i++) {
            await this.frame();
            look();
            await this.transfer(value);
            look();
        }
        for (let i = 0; i < 10; i++) {
            await this.frame();
            await this.transfer(0x00);
        }
        this.syncEndAt = performance.now();
        return theirs;
    }

    /**
     * The other game's value in a sync of `high`'s range, before this end sends its own: what its player chose in a menu or a battle.
     * The other game sends its unit of each exchange first, so its sync's first unit is on the board before this end has sent
     * anything; its other exchanges meanwhile (screens, a battle's menus) are answered so that it goes on. Resolves with the unit,
     * which stays on the board for the sync that follows, or with a block's FD when the other game has gone on to the table's blocks.
     */
    async peek(high) {
        await this.afterSync();
        for (;;) {
            this._check();
            const { result, unit } = await this.lookUnit(high, true);
            if (result === LEFT) return unit;
            await sleep(result === ANSWERED ? PEEK_AGAIN_MS : PEEK_MS);
        }
    }

    /**
     * The other game's next unit without answering it, for up to `timeoutMs`: null when none came. A unit in `high`'s range or a
     * block's FD stays for what takes it; so does any other, which the other game waits on.
     */
    async look(high, timeoutMs) {
        const end = performance.now() + timeoutMs;
        for (;;) {
            this._check();
            const { result, unit } = await this.lookUnit(high, false);
            if (result === LEFT || result === WAITING) return unit;
            if (performance.now() >= end) return null;
            await sleep(PEEK_MS);
        }
    }

    /**
     * Gen 2's Link_EnsureSync (Serial_ExchangeSyncBytes): D0 | ours twice and the 00 after the buffer, a frame apart, the first reply
     * ignored, until a reply in the D range. Returns the other side's nybble.
     */
    async ensureSync(ours) {
        const value = 0xD0 | (ours & 0x0F);
        for (;;) {
            const replies = [];
            for (const byte of [value, value, 0x00]) {
                await this.frame();
                replies.push(await this.exchangeByte(byte));
            }
            for (const reply of replies.slice(1)) {
                if ((reply & 0xF0) === 0xD0) return reply & 0x0F;
            }
        }
    }

    /**
     * Gen 1's link menu (Serial_ExchangeLinkMenuSelection): `selection` (D0 | cursor, plus 04 with A pressed) twice and a 00, a frame
     * apart, until a reply in the D range that pressed A or B, or until ours did and theirs is in the D range. Returns their byte.
     */
    async linkMenu(selection) {
        for (;;) {
            const replies = [];
            for (const byte of [selection, selection, 0x00]) {
                await this.frame();
                replies.push(await this.exchangeByte(byte));
            }
            const theirs = replies.slice(1).find((reply) => (reply & 0xF0) === 0xD0);
            if (theirs === undefined) continue;
            if ((theirs & 0x0C) || (selection & 0x0C)) {
                // The clocking side starts one more transfer before it leaves the menu
                await this.frames(2);
                await this.transfer(NO_DATA);
                return theirs;
            }
        }
    }

    /**
     * Gen 1's link menu when another console decides (two consoles linked through one page): nothing pressed here (D0) until
     * `pick()` gives the other console's selection, which then goes out instead. Resolves with the selection both games go with:
     * the other game's when its player pressed first, else ours, which it takes even when its player pressed in the same exchange
     * (the clocking side's choice wins).
     */
    async followLinkMenu(pick) {
        for (;;) {
            const ours = pick() ?? 0xD0;
            const replies = [];
            for (const byte of [ours, ours, 0x00]) {
                await this.frame();
                replies.push(await this.exchangeByte(byte));
            }
            const theirs = replies.slice(1).find((reply) => (reply & 0xF0) === 0xD0);
            if (theirs === undefined || !((theirs | ours) & 0x0C)) continue;
            await this.frames(2);
            await this.transfer(NO_DATA);
            return (ours & 0x0C) ? ours : theirs;
        }
    }

    /**
     * Serial_ExchangeBytes, with only the serial interrupt on (the blocks at the table): `data` goes out from its first byte, which
     * is sent again until an FD comes back; from then on every reply is stored, FE included. Returns data.length replies.
     */
    async exchangeBytes(data, onProgress = null) {
        const received = new Uint8Array(data.length);
        let ignoring = true;
        let at = 0;
        while (at < data.length) {
            const reply = await this.transfer(data[at]);
            if (ignoring) {
                if (reply === PREAMBLE) ignoring = false;
                continue;
            }
            received[at++] = reply;
            if (onProgress && (at & 0x1F) === 0) onProgress(at, data.length);
        }
        this.afterBlocks = true;
        return received;
    }

    /** Gen 2's mail block: every byte goes out and every reply is stored, from the first. */
    async exchangeAll(data, onProgress = null) {
        const received = new Uint8Array(data.length);
        for (let at = 0; at < data.length; at++) {
            received[at] = await this.transfer(data[at]);
            if (onProgress && ((at + 1) & 0x1F) === 0) onProgress(at + 1, data.length);
        }
        this.afterBlocks = true;
        return received;
    }

    /** A plain transfer of `byte` a frame after the last (the 00s the clocking side sends before the blocks). */
    async send(byte) {
        await this.frame();
        return this.transfer(byte);
    }

    /** Skips a run of `filler` at the start of a received block (the other side's preamble), then takes `length` bytes. */
    static afterPreamble(received, length, fillers = [PREAMBLE]) {
        let at = 0;
        while (at < received.length && fillers.includes(received[at])) at++;
        const out = new Uint8Array(length);
        out.set(received.subarray(at, at + length));
        return out;
    }
}

VcGame.NO_DATA = NO_DATA;
VcGame.PREAMBLE = PREAMBLE;
