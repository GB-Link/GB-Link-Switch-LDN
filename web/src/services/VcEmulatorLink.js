/**
 * The emulated game linked to a 3DS through the ESP32 board. The board stands in for the 3DS's end of the cable and drives the
 * clock, as it does for a cartridge behind a GB-Link; this page stands in for that GB-Link: it answers the board's Game Boy mode
 * request and shifts each byte the board clocks into the game, which is the slave (and Player 2, as the hosting 3DS's game is).
 */
import { GB_CHANNEL, GbFrameParser, buildGbFrame } from './VcWire.js?v=108';

const PICO_CMD = { SET_MODE: 0x00, CANCEL: 0x01 };
const PICO_MODE_GB_LINK = 0x02;
const STATUS_GB_MODE_ACTIVE = Uint8Array.of(0x0a, 0xff);
const STATUS_GB_SESSION_FINISHED = Uint8Array.of(0x0c, 0xff);
// What the board reads when the game did not take a byte: nobody shifted
const UNHEARD = 0xff;

export class VcEmulatorLink {
    constructor(board, emulator) {
        this.board = board;
        this.emulator = emulator;
        this.parser = new GbFrameParser(64);
        this.running = false;
        this._queue = Promise.resolve();
        this._onPico = (event) => this._receive(event.detail);
        this.exchanges = 0;
    }

    /** `title`: the game's header title (0x134), which tells the board its generation. */
    async start({ title, name, log = false }) {
        this.parser = new GbFrameParser(64);
        this.running = true;
        this.exchanges = 0;
        this.board.addEventListener('pico', this._onPico);
        try {
            await this.board.startPico({ title, name, log });
        } catch (error) {
            this.board.removeEventListener('pico', this._onPico);
            this.running = false;
            throw error;
        }
    }

    async stop() {
        if (!this.running) return;
        this.running = false;
        this.board.removeEventListener('pico', this._onPico);
        await this.board.stop();
    }

    _receive(bytes) {
        for (const frame of this.parser.push(bytes)) {
            if (frame.channel === GB_CHANNEL.COMMAND) this._command(frame.payload);
            else if (frame.channel === GB_CHANNEL.DATA) {
                const data = frame.payload.slice();
                // The board waits for each answer before the next byte; keep them in order all the same
                this._queue = this._queue.then(() => this._clock(data));
            }
        }
    }

    _command(payload) {
        if (!payload.length) return;
        if (payload[0] === PICO_CMD.SET_MODE && payload[1] === PICO_MODE_GB_LINK) {
            this.board.sendPico(buildGbFrame(GB_CHANNEL.STATUS, STATUS_GB_MODE_ACTIVE)).catch(() => {});
        } else if (payload[0] === PICO_CMD.CANCEL) {
            this.board.sendPico(buildGbFrame(GB_CHANNEL.STATUS, STATUS_GB_SESSION_FINISHED)).catch(() => {});
        }
        // The voltage and timing commands have nothing to set here
    }

    async _clock(data) {
        if (!this.running) return;
        const replies = new Uint8Array(data.length);
        for (let i = 0; i < data.length; i++) {
            const answer = await this.emulator.exchangeNow(data[i]);
            replies[i] = answer ?? UNHEARD;
            this.exchanges++;
        }
        if (this.running) await this.board.sendPico(buildGbFrame(GB_CHANNEL.DATA, replies)).catch(() => {});
    }
}
