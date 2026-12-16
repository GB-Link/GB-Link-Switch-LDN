/**
 * The emulated game linked to a 3DS through the ESP32 board. The board joins the 3DS's room and stands in for the 3DS's end of the
 * cable; the game drives the clock, and each byte it shifts goes to the board as one transfer of the cable's master (startXfer, as
 * the trade code clocks it), the byte the 3DS's end shifted back completing the game's transfer, which waits for it as for a slow
 * cable. The game is Player 1 and the hosting 3DS's game Player 2, as on a cable. A Gen 1 battle's random numbers are the 3DS's
 * own all the same (VcBattleRandom), and the game draws them as the 3DS does.
 */
import { LINK_LATER } from '../emulator/GameBoyEmulator.js?v=108';
import { VcBattleRandom, battleRandomHook } from './VcBattleRandom.js?v=108';
import { ROOM } from './VcWire.js?v=108';

// What the game reads when the board is gone: nobody shifted
const UNHEARD = 0xff;

export class VcEmulatorLink {
    constructor(board, emulator) {
        this.board = board;
        this.emulator = emulator;
        this.running = false;
        this._queue = Promise.resolve();
        this.exchanges = 0;
        this._random = null;
        this._seed = null;
        this._onState = (event) => this._seedFrom(event.detail);
        // Called once if the board's firmware (before 2.3.5) cannot tell a Gen 1 room's battle seed: battles will differ by chance
        this.onUnseeded = null;
        this._unseededTold = false;
    }

    /** `title`: the game's header title (0x134), which tells the board its generation. */
    async start({ title, name, log = false }) {
        this.running = true;
        this.exchanges = 0;
        try {
            await this.board.startXfer({ title, name, log });
        } catch (error) {
            this.running = false;
            throw error;
        }
        this._hookRandom();
        this.emulator.setLinkClockHandler((byte) => {
            if (!this.running) return -1;
            this._queue = this._queue.then(() => this._exchange(byte));
            return LINK_LATER;
        }, true);
    }

    async stop() {
        if (!this.running) return;
        this.running = false;
        this.emulator.setLinkClockHandler(null);
        this.emulator.answerLink(UNHEARD); // a transfer still held goes on as with nothing on the cable
        this.board.removeEventListener('state', this._onState);
        this.emulator.setRomHook(-1);
        this._random = null;
        this._seed = null;
        await this.board.stop();
    }

    async _exchange(byte) {
        if (!this.running) return;
        let reply = UNHEARD;
        try {
            ({ byte: reply } = await this.board.xfer(byte));
        } catch (_) {
            // The board is gone, and the run with it
        }
        this.exchanges++;
        if (this.running) this.emulator.answerLink(reply);
    }

    /** The game's battle random numbers come from the 3DS's generator while the wireless session has a seed. */
    _hookRandom() {
        const at = this.emulator.rom ? battleRandomHook(this.emulator.rom) : -1;
        if (at < 0) return;
        this.board.addEventListener('state', this._onState);
        this._seedFrom(this.board.state);
        this.emulator.setRomHook(at, () => (this._random ? this._random.next() : -1));
    }

    _seedFrom(state) {
        if (state?.room === ROOM.JOINED && state.seeds === false && !this._unseededTold) {
            this._unseededTold = true;
            this.onUnseeded?.();
        }
        const seed = state?.seed ?? null;
        if (seed === this._seed) return;
        this._seed = seed;
        this._random = seed === null ? null : new VcBattleRandom(seed);
    }
}
