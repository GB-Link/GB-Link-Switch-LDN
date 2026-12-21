/**
 * The GB Link mode's passive mode, from the page's side (GB-Link firmware 3.0 and the
 * in-page emulator): the Game Boy drives the clock and plays Player 1, and the adapter
 * answers each transfer with the bytes queued here, or with the idle byte.
 *
 * A byte exchange queues one byte and waits for the Game Boy's answer to it, however
 * long the game takes to clock it. A section loads a whole block into the adapter,
 * which then answers the game's preamble and block by itself, and is read back once
 * the game is through.
 *
 * transport: sendCommand(bytes), writeBytes(bytes), readBytesRaw(length, timeoutMs).
 * The adapter answers its queries on the data channel.
 */

const CMD = {
    SET_ACTIVE: 0x33,
    SET_PASSIVE: 0x34,
    SET_IDLE: 0x36,
    CLEAR_QUEUES: 0x37,
    RESTART: 0x38,
    LOAD_SECTION: 0x39,
    SECTION_LOADED: 0x3A,
    START_SECTION: 0x3B,
    SECTION_STATUS: 0x3C,
    READ_SECTION: 0x3D,
    END_SECTION: 0x3E,
};

const CHUNK_BYTES = 56;
const READ_CHUNK = 60;
const QUERY_TIMEOUT_MS = 1000;
const POLL_MS = 10;
// Firmware 3.0 keeps 1023 bytes for the game and 24 host packets. Keeping 900 bytes in flight
// lets the page refill while the Game Boy clocks without reaching either limit.
const STREAM_BYTES = 900;
const STREAM_WAIT_MS = 100;
// The game stops clocking one byte before the end of our block: once only that one
// is left for this long, the section is through
const LAST_BYTE_MS = 1000;
// Back in active mode, the passive answers still in flight have all come once nothing came for this long
const QUIET_MS = 50;
const LOAD_ATTEMPTS = 5;
// What a game sends each frame while it waits for its link partner
const WAITING_FOR_PARTNER = 0x01;

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const readU32 = (bytes, at) => (bytes[at] | (bytes[at + 1] << 8) | (bytes[at + 2] << 16) | (bytes[at + 3] << 24)) >>> 0;

export function sectionChecksum(bytes) {
    let sum = 0;
    for (let i = 0; i < bytes.length; i++) sum = (sum + (bytes[i] << (8 * (i % 4)))) >>> 0;
    return sum;
}

export class GbLinkPassive {
    constructor(transport) {
        this.transport = transport;
        this.master = false;
        this._bytes = [];
        this._unanswered = 0;
    }

    async _command(bytes) {
        await this.transport.sendCommand(new Uint8Array(bytes));
    }

    async _readFrame(timeoutMs) {
        const frame = await this.transport.readBytesRaw(64, timeoutMs);
        return frame && frame.length ? frame : null;
    }

    // Reads until nothing has come for QUIET_MS
    async _drain() {
        this._bytes = [];
        this._unanswered = 0;
        while (await this._readFrame(QUIET_MS)) { /* stale */ }
    }

    /** The Game Boy drives the clock (Player 1), or the adapter does again (Player 2). */
    async setMaster(on) {
        if (on) {
            await this._drain();
            await this._command([CMD.SET_PASSIVE]);
            this.master = true;
        } else {
            await this._command([CMD.CLEAR_QUEUES]);
            await this._command([CMD.SET_ACTIVE]);
            this.master = false;
            await this._drain();
        }
    }

    /** Forgets the bytes queued for the Game Boy and the answers still to come: the adapter starts over on the idle byte. */
    async restart() {
        await this._command([CMD.RESTART]);
        await this._drain();
    }

    /** The byte the Game Boy gets while nothing is queued. */
    async setIdleByte(byte) {
        await this._command([CMD.SET_IDLE, byte & 0xFF]);
    }

    /**
     * Queues a byte and resolves with the Game Boy's byte of that transfer, or null once
     * isStopped() says so. Answers to bytes queued by exchanges that were stopped are
     * skipped first.
     */
    async exchange(byte, isStopped = () => false) {
        await this.transport.writeBytes(new Uint8Array([byte & 0xFF]));
        this._unanswered++;
        for (;;) {
            while (this._bytes.length === 0) {
                if (isStopped()) return null;
                const frame = await this._readFrame(200);
                if (frame) this._bytes.push(...frame);
            }
            const answer = this._bytes.shift();
            if (--this._unanswered === 0) return answer;
        }
    }

    /**
     * Sends a byte stream while the Game Boy clocks it, keeping the adapter's queue fed and
     * returning the Game Boy's byte from each transfer. This is the same full-duplex stream a
     * real link carries; the page can supply a fixed ACE or loader command without a round trip
     * per byte. Any bytes already received belong to an earlier exchange.
     */
    async writeBuffered(data, isStopped = () => false) {
        if (this._bytes.length) throw new Error('The passive link has unread bytes before a buffered transfer');
        const bytes = Uint8Array.from(data);
        const received = new Uint8Array(bytes.length);
        let written = 0;
        let got = 0;

        const topUp = async () => {
            while (written < bytes.length && written - got < STREAM_BYTES && !isStopped()) {
                const count = Math.min(CHUNK_BYTES, bytes.length - written, STREAM_BYTES - (written - got));
                await this.transport.writeBytes(bytes.subarray(written, written + count));
                written += count;
            }
        };

        await topUp();
        while (got < received.length && !isStopped()) {
            const frame = await this._readFrame(STREAM_WAIT_MS);
            if (frame) {
                for (const byte of frame) {
                    if (got < received.length) received[got++] = byte;
                    else this._bytes.push(byte);
                }
            }
            await topUp();
        }
        return isStopped() || got < received.length ? null : received;
    }

    /**
     * Gives `byte` to a game that waits for its link partner and resolves with true once
     * the game has taken it (its 01 came back with it), or with false once isStopped() says so.
     * The adapter's program counts the clock's edges from the start of passive mode, and a
     * Game Boy that starts driving its clock line later can find it bits into a byte. Then
     * every 01 comes back as a single higher bit and the game never gets the byte whole, so
     * the program starts over between two of the game's transfers (`onRestart(answer)`).
     */
    async connect(byte, isStopped = () => false, onRestart = null) {
        for (;;) {
            const answer = await this.exchange(byte, isStopped);
            if (answer === null) return false;
            if (answer === WAITING_FOR_PARTNER) return true;
            if (answer > WAITING_FOR_PARTNER && (answer & (answer - 1)) === 0) {
                onRestart?.(answer);
                await this.restart();
            } else {
                await sleep(POLL_MS);
            }
        }
    }

    // A query's answer: the frame that starts with its command byte
    async _query(bytes, length) {
        await this._command(bytes);
        const end = Date.now() + QUERY_TIMEOUT_MS;
        while (Date.now() < end) {
            const frame = await this._readFrame(Math.max(1, end - Date.now()));
            if (frame && frame[0] === bytes[0] && frame.length >= length) return frame;
        }
        return null;
    }

    /**
     * Loads a block for the next section: the adapter answers `waiting` until the game
     * sends `preamble`, the preamble while the game repeats it, then the block.
     */
    async sendSection(block, preamble, waiting, isStopped = () => false) {
        const data = Uint8Array.from(block);
        const checksum = sectionChecksum(data);
        for (let attempt = 0; attempt < LOAD_ATTEMPTS && !isStopped(); attempt++) {
            await this._drain();
            await this._command([CMD.LOAD_SECTION, preamble & 0xFF, waiting & 0xFF]);
            for (let i = 0; i < data.length; i += CHUNK_BYTES) {
                await this.transport.writeBytes(data.subarray(i, i + CHUNK_BYTES));
            }
            const loaded = await this._query([CMD.SECTION_LOADED], 9);
            if (loaded && readU32(loaded, 1) === checksum && readU32(loaded, 5) === data.length) {
                await this._command([CMD.START_SECTION]);
                return true;
            }
        }
        if (!isStopped()) throw new Error('The adapter did not take the section data');
        return false;
    }

    /**
     * Waits for the game to finish the section and returns its block. onProgress(sent)
     * tells how many of our bytes the game has taken.
     */
    async sectionResult(total, isStopped = () => false, onProgress = null) {
        let ready = 0;
        let lastOnlySince = null;
        let skippedLast = false;
        while (!isStopped()) {
            const status = await this._query([CMD.SECTION_STATUS], 10);
            if (status) {
                let done = status[1] === 1;
                ready = readU32(status, 2);
                const left = readU32(status, 6);
                onProgress?.(total - left);
                if (!done && left <= 1) {
                    lastOnlySince ??= Date.now();
                    if (Date.now() - lastOnlySince >= LAST_BYTE_MS) {
                        done = true;
                        skippedLast = left === 1;
                    }
                }
                if (done) break;
            }
            await sleep(POLL_MS);
        }
        const block = [];
        while (ready > 0 && !isStopped()) {
            const reply = await this._query([CMD.READ_SECTION, Math.min(ready, READ_CHUNK)], 2);
            if (!reply || reply[1] === 0) break;
            block.push(...reply.subarray(2, 2 + reply[1]));
            ready -= reply[1];
        }
        if (skippedLast) block.push(0);
        await this._command([CMD.END_SECTION]);
        return block;
    }
}
