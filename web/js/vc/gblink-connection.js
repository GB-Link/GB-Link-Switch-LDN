// The GB-Link from step 2 as the trade code's link to a Game Boy, what the Pokémon page's UsbConnection and SerialConnection
// give it (src/services): a byte out and the Game Boy's answer back on the data channel, commands on the command channel, and
// with firmware 3.0 or newer the passive mode, in which the Game Boy drives the clock and plays Player 1 (GbLinkPassive).

import { GbLinkPassive } from '../../src/services/GbLinkPassive.js?v=108';

const COMMAND = { SET_MODE: 0x00, CANCEL: 0x01, VOLTAGE_3V3: 0x40, VOLTAGE_5V: 0x41 };
const GB_LINK_MODE = 0x02;

export class GbLinkTradeConnection {
    /** adapter: GbLinkUsb or GbLinkSerial (gblink.js), connected. passive: its firmware has the passive mode. */
    constructor(adapter, passive) {
        this.adapter = adapter;
        this.isConnected = true;
        this.isNewFirmware = true;
        this.passiveLink = passive ? new GbLinkPassive(this) : null;
        this.frames = [];
        this.waiters = [];
        this.onGameBytes = (payload) => this.take(payload.slice());
        adapter.onGameBytes = this.onGameBytes;
    }

    // A Game Boy and a Game Boy Color run the link port at 5 V
    async start() {
        await this.setVoltage('5v');
        await this.drain();
        await this.setMode(GB_LINK_MODE);
    }

    // Out of the Game Boy link mode and back at the 3.3 V the adapter starts with, which the Game Boy Advance needs
    async stop() {
        if (!this.isConnected) return;
        try {
            if (this.passiveLink?.master) await this.passiveLink.setMaster(false);
            await this.sendCommand([COMMAND.CANCEL]);
            await this.setVoltage('3v3');
        } catch {
            // the adapter went away
        }
        this.release();
    }

    release() {
        if (this.adapter.onGameBytes === this.onGameBytes) this.adapter.onGameBytes = null;
        this.isConnected = false;
        this.frames = [];
        for (const waiter of this.waiters.splice(0)) waiter(null);
    }

    take(frame) {
        const waiter = this.waiters.shift();
        if (waiter) waiter(frame);
        else this.frames.push(frame);
    }

    // The next data frame, or null after timeoutMs
    next(timeoutMs) {
        if (this.frames.length) return Promise.resolve(this.frames.shift());
        if (!this.isConnected) return Promise.resolve(null);
        return new Promise((resolve) => {
            const timer = setTimeout(() => {
                const at = this.waiters.indexOf(waiter);
                if (at >= 0) this.waiters.splice(at, 1);
                resolve(null);
            }, timeoutMs);
            const waiter = (frame) => { clearTimeout(timer); resolve(frame); };
            this.waiters.push(waiter);
        });
    }

    sendCommand(bytes) {
        if (!this.isConnected) return Promise.reject(new Error('Not connected'));
        return this.adapter.sendCommand(Uint8Array.from(bytes));
    }

    writeByte(byte) {
        return this.writeBytes([byte]);
    }

    writeBytes(bytes) {
        if (!this.isConnected) return Promise.reject(new Error('Not connected'));
        return this.adapter.sendData(Uint8Array.from(bytes));
    }

    async readByte(timeoutMs = 2000) {
        const frame = await this.next(timeoutMs);
        if (!frame) {
            if (!this.isConnected) throw new Error('Not connected');
            throw Object.assign(new Error(`The adapter did not answer within ${timeoutMs} ms`), { isTimeout: true });
        }
        return frame[0];
    }

    async readBytesRaw(length = 64, timeoutMs = 100) {
        return (await this.next(timeoutMs)) ?? new Uint8Array(0);
    }

    // Bytes left from before: a previous session's
    async drain() {
        this.frames = [];
        for (let i = 0; i < 32 && (await this.readBytesRaw(64, 50)).length; i++) { /* stale */ }
    }

    setVoltage(mode) {
        return this.sendCommand([mode === '5v' ? COMMAND.VOLTAGE_5V : COMMAND.VOLTAGE_3V3]);
    }

    setMode(mode) {
        return this.sendCommand([COMMAND.SET_MODE, mode]);
    }
}
