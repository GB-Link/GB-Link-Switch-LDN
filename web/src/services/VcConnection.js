/**
 * The 3DS as this page's Game Boy, through the ESP32 board: every transfer is one the page clocks and the board passes to the 3DS's
 * end of the cable (VcBoard.startXfer). The trade and battle code reach the 3DS through VcTrading's routines, which call exchange() and peek();
 * the GB-Link adapter's settings have nothing to set here.
 */

// The board takes a game's generation from its title (the cartridge header's): any Gen 1 or Gen 2 Virtual Console game links
const TITLES = { 1: 'POKEMON RED', 2: 'POKEMON_GLD' };

export class VcConnection {
    constructor(board) {
        this.board = board;
        this.isConnected = true;
        this.isNewFirmware = true;
        this.started = false;
        this.lastSent = 0xFE;
    }

    /**
     * Starts the board's link for a game of generation `gen` (1 or 2), or with 0 for the generation of the 3DS's room, which the
     * board's 'state' event tells once it has joined it. With `log` the board reports what its link goes through.
     */
    async start(gen, { log = false } = {}) {
        await this.board.startXfer({ title: TITLES[gen], log });
        this.started = true;
    }

    async stop() {
        if (!this.started) return;
        this.started = false;
        await this.board.stop().catch(() => {});
    }

    /** One transfer: resolves with the byte the 3DS's end shifted back. */
    async exchange(byte) {
        const { byte: reply } = await this.board.xfer(byte);
        return reply;
    }

    /** The 3DS's next unit without a transfer of this end's (VcBoard.peek). */
    peek(high, answer) {
        return this.board.peek(high, answer);
    }

    async connect() {}

    async disconnect() {
        await this.stop();
        this.isConnected = false;
    }

    async writeByte(byte) { this.lastSent = byte; }
    async readByte() { return this.exchange(this.lastSent); }

    async setVoltage() { return true; }
    async setMode() { return true; }
    async setTimingConfig() { return true; }
    async setLed() { return true; }
    async drain() {}
}
