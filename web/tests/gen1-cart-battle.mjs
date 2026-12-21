// Tests for the stock-cartridge Gen 1 battle bridge; no hardware:
// node web/tests/gen1-cart-battle.mjs (also run by web/tests/run.mjs)

import { createHash } from 'node:crypto';
import { pathToFileURL } from 'node:url';

const FD = 0xFD;
const NO_INPUT = 0xFE;
const RED_SEED = 0x12345678;
const EXPECTED_OVERLAY_SHA256 = '5af371bc3fe14cb8545bc08ba31329ca85e0bf98bf92f4264d6ce7378e5a3152';

const concat = (...parts) => {
    let length = 0;
    for (const part of parts) length += part.length;
    const out = new Uint8Array(length);
    let at = 0;
    for (const part of parts) {
        out.set(part, at);
        at += part.length;
    }
    return out;
};

const hex = (bytes) => Array.from(bytes, (byte) => byte.toString(16).padStart(2, '0')).join(' ');

const sampleParty = (count, fill = 0xAA) => {
    const raw = new Uint8Array(418).fill(fill);
    raw[10] = 0x50;
    raw[11] = count;
    for (let i = 0; i < count; i++) raw[12 + i] = i + 1;
    raw[18] = 0xFF;
    return raw;
};

class FakeCartridgeLink {
    constructor({ afterBattleRng = null, loader, payload }) {
        this.loader = loader;
        this.payload = payload;
        this.passive = true;
        this.ready = false;
        this.bank = 0;
        this.sram = Array.from({ length: 4 }, () => new Uint8Array(0x2000));
        this.wram = new Uint8Array(0x2000);
        this.afterBattleRng = afterBattleRng;
        this.aceSent = false;
        this.loaderInstalled = false;
        this.execs = [];
        this.rngWrites = [];
        this.runtimeTags = [];
        this.commands = [];
        this.setupExecuted = false;
        this.launches = 0;
    }

    async setIdleByte() {}
    async restart() {}

    async exchange(byte) {
        if (byte !== 0x60) throw new Error(`unexpected table sync ${byte.toString(16)}`);
        return FD;
    }

    _read(address, length) {
        if (address >= 0xC000) return this.wram.slice(address - 0xC000, address - 0xC000 + length);
        if (address >= 0xA000 && address < 0xC000) {
            const at = address - 0xA000;
            return this.sram[this.bank].slice(at, at + length);
        }
        throw new Error(`unsupported read at $${address.toString(16)}`);
    }

    _write(address, bytes) {
        if (address >= 0xC000) this.wram.set(bytes, address - 0xC000);
        else if (address >= 0xA000 && address < 0xC000) this.sram[this.bank].set(bytes, address - 0xA000);
        else throw new Error(`unsupported write at $${address.toString(16)}`);
    }

    async writeBuffered(data, stopped = () => false) {
        if (stopped()) return null;
        const bytes = Uint8Array.from(data);
        this.commands.push(bytes);
        const replies = new Uint8Array(bytes.length);
        const command = bytes[0] === FD ? bytes[1] : -1;

        if (bytes.length === 660) {
            this.aceSent = true;
            replies.set([0x91, 0xE6, 0x77], replies.length - 3);
            return replies;
        }
        if (bytes[0] === this.loader[0] && bytes.length === this.loader.length + 48) {
            this.loaderInstalled = bytes.slice(0, this.loader.length).every((byte, i) => byte === this.loader[i]);
            replies.fill(NO_INPUT);
            return replies;
        }
        if (command === 0) {
            if (bytes.length !== 6) throw new Error(`invalid select command (${bytes.length})`);
            this.bank = bytes[3];
            return replies;
        }
        if (command === 1) {
            const address = bytes[2] | (bytes[3] << 8);
            const length = bytes[4] | (bytes[5] << 8);
            if (bytes.length !== length + 13 || bytes[6] !== FD) throw new Error('bad write command');
            const payload = bytes.slice(7, 7 + length);
            this._write(address, payload);
            if (address === this.payload.rngStateAddress) this.rngWrites.push(Uint8Array.from(payload));
            if (address === this.payload.runtimeTagAddress) this.runtimeTags.push(Uint8Array.from(payload));
            const statusAt = length + 7;
            const sum = payload.reduce((total, byte) => (total + byte) & 0xFFFF, 0);
            replies.set([0, sum & 0xFF, sum >> 8, 0], statusAt + 2);
            return replies;
        }
        if (command === 2) {
            const address = bytes[2] | (bytes[3] << 8);
            const length = bytes[4] | (bytes[5] << 8);
            replies.set(this._read(address, length), bytes.length === length + 8 ? 8 : 2);
            return replies;
        }
        if (command === 3) {
            const address = bytes[2] | (bytes[3] << 8);
            this.execs.push(address);
            if (address === this.payload.setupAddress) {
                if (this.setupExecuted) {
                    this.launches++;
                    const at = this.payload.rngStateAddress - 0xA000;
                    const rng = this.sram[0].slice(at, at + this.payload.rngStateLength);
                    if (this.afterBattleRng) {
                        this.sram[3].set(this.afterBattleRng(rng, this.launches), this.payload.rngMetadataSaveAddress - 0xA000);
                    }
                } else {
                    this.setupExecuted = true;
                }
            }
            return replies;
        }
        throw new Error(`unexpected cartridge command ${bytes.slice(0, 12).map((b) => b.toString(16)).join(' ')}`);
    }
}

class FakeProtocol {
    constructor(party = null, encodeParty = null) {
        this.SPECIAL_SECTIONS_LEN = [10, 418, 197];
        this.stopTrade = false;
        this.sitCalls = [];
        this.bufferedCalls = 0;
        this.doBattleCalls = [];
        this.fedSections = [];
        this.p1Random = null;
        this.random = Uint8Array.from({ length: 10 }, (_, i) => 0x20 + i);
        this.storedPeerFll = null;
        if (party) {
            const { wire, patches } = encodeParty(party);
            this.ownPokemon = { createTradingData: () => [new Uint8Array(10), wire, patches] };
        }
    }

    async sitToTable(initial = 0) { this.sitCalls.push(initial); return true; }
    async bufferedBattle() { this.bufferedCalls++; return true; }
    async doBattle(close = false) { this.doBattleCalls.push(close); }
    async readSection() { return null; }
    async getRandomBattle() { return Uint8Array.from(this.random); }
    sendP1RandomData(data) { this.p1Random = Uint8Array.from(data); }
}

const tick = () => new Promise((resolve) => setImmediate(resolve));

export async function testGen1CartBattle(check) {
    globalThis.window ??= {};
    const payload = await import('../src/services/Gen1BattlePayload.js');
    const bridge = await import('../src/services/Gen1CartBattle.js');
    const { GbLinkPassive } = await import('../src/services/GbLinkPassive.js');
    const { RBYUtils } = await import('../src/services/RBYUtils.js');
    const { linkMenuChoice } = await import('../src/services/RBYCableClub.js');
    const P = payload.GEN1_BATTLE_PAYLOAD;
    const { UNIVERSAL, LOADER, SETUP, LAUNCH, EXIT, OVERLAY } = payload;

    check(linkMenuChoice(0xD4) === 'trade' && linkMenuChoice(0xD5) === 'battle' && linkMenuChoice(0xD8) === 'cancel',
        'Gen 1 room selection still distinguishes Trade Center, Colosseum and cancel');

    // ---- generated payload and fixed interface

    check(P.overlayAddress === 0xA598 && P.overlayEntry === 0xBF52 && P.rngStateAddress === 0xBF32,
        'payload uses the current SRAM overlay and RNG-state addresses');
    check(P.rngStateAddress + P.rngStateLength === 0xBF3C && P.overlayEntry >= P.overlayAddress && P.overlayEntry < P.overlayAddress + OVERLAY.length,
        'RNG state and overlay entry stay inside their fixed regions');
    check(P.runtimeTagAddress === 0xCB10 && P.partyBackupSaveBank === 3
        && P.partyBackupSaveAddress === 0xBE1A,
    'runtime tag and healed-party backup constants match setup.asm and exit.asm');
    check(UNIVERSAL.length === 636 && LOADER.length === 256 && SETUP.length === 377 && LAUNCH.length === 71 && EXIT.length === 128 && OVERLAY.length === 6760,
        'generated payload sizes match the manifest');
    check(createHash('sha256').update(OVERLAY).digest('hex') === EXPECTED_OVERLAY_SHA256,
        'generated overlay has the verified SHA-256');
    check(LAUNCH.at(-3) === 0xC3 && (LAUNCH.at(-2) | (LAUNCH.at(-1) << 8)) === P.overlayEntry,
        'battle launcher jumps to the generated overlay entry');
    check(hex(LAUNCH).includes('ea 37 bf'), 'battle launcher resets the per-battle RNG list index');

    // ---- ACE and ROM identification

    const ace = bridge.buildAcePrefix();
    check(ace.length === 660 && ace.slice(0, 4).every((b) => b === 0) && ace.slice(4, 12).every((b) => b === FD),
        'ACE prefix has the universal payload preamble');
    check(ace.slice(12, 12 + UNIVERSAL.length).every((b, i) => b === UNIVERSAL[i])
        && ace.slice(12 + UNIVERSAL.length, 12 + UNIVERSAL.length + 4).every((b) => b === 0)
        && ace.slice(12 + UNIVERSAL.length + 4, 12 + UNIVERSAL.length + 8).every((b) => b === FD)
        && ace.slice(-4).join() === '1,1,1,0',
    'ACE prefix carries the exact universal payload, checksum request and ROM-specific handoff');

    const redReply = new Uint8Array(660);
    redReply.set([0x91, 0xE6, 0x77], 640);
    const blueReply = new Uint8Array(660);
    blueReply.set([0x9D, 0x0A, 0x27], redReply.length - 3);
    check(bridge.identifyAceRom(redReply)?.name === 'Pokémon Red (English)', 'ACE checksum identifies English Red');
    check(bridge.identifyAceRom(blueReply)?.name === 'Pokémon Blue (English)', 'ACE checksum identifies English Blue');
    const wrongSafety = Uint8Array.from(blueReply);
    wrongSafety[wrongSafety.length - 1] ^= 1;
    check(bridge.identifyAceRom(wrongSafety) === null, 'ACE checksum rejects a bad safety byte');
    const yellowLike = new Uint8Array(660);
    yellowLike.set([0x6C, 0x9E, ((0x6C + 0x9E) & 0x7F)], 657);
    check(bridge.identifyAceRom(yellowLike) === null, 'ACE checksum rejects unsupported cartridges');

    // ---- RNG metadata continuation and index reset

    const seedBytes = Uint8Array.of(0x78, 0x56, 0x34, 0x12);
    const initial = bridge.initialRngMetadata(RED_SEED);
    check(initial.length === 10 && initial.slice(0, 4).join() === seedBytes.join() && initial[4] === 0
        && initial[5] === 0 && initial.slice(6).join() === seedBytes.join(), 'initial RNG metadata stores the state and room tag');
    check(bridge.rngMetadataMatches(initial, RED_SEED) && !bridge.rngMetadataMatches(initial, RED_SEED ^ 1),
        'saved RNG metadata only continues for the same room seed');
    const saved = Uint8Array.of(0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 7, ...seedBytes);
    const resumed = bridge.rngMetadataForBattle(saved, RED_SEED);
    check(resumed.slice(0, 5).join() === saved.slice(0, 5).join() && resumed[5] === 0
        && resumed.slice(6).join() === seedBytes.join(), 'a rematch continues the LCG state but resets the list index');
    const stale = bridge.rngMetadataForBattle(Uint8Array.of(1, 2, 3, 4, 5, 9, 0, 0, 0, 0), RED_SEED);
    check(stale.slice(0, 5).join() === '120,86,52,18,0' && stale[5] === 0
        && stale.slice(6).join() === seedBytes.join(), 'metadata from another room starts from the room seed');
    check(bridge.runtimeTag(RED_SEED).join() === '120,86,52,18',
        'same-room rematches pass the exact room seed tag to setup');

    // ---- party conversion and FLL layout

    const raw = sampleParty(2);
    raw[0x20] = 0xFE;
    const encoded = bridge.encodeCartridgeParty(raw);
    check(encoded.wire.length === P.partyLength && encoded.patches.length === P.patchLength
        && raw[0x20] === 0xFE && encoded.wire[0x20] === 0xFF && encoded.patches[7] === 0x0E,
    'party encoding escapes 0xFE and records its position without mutating the source');
    const restored = Uint8Array.from(encoded.wire);
    RBYUtils.applyPatches(restored, encoded.patches, false);
    check(restored.every((byte, i) => byte === raw[i]), 'encoded cartridge party applies back byte for byte');
    const fll = bridge.buildPartyFll(raw);
    check(fll.length === 625 && fll.subarray(0, 10).every((b) => b === 0)
        && fll.subarray(10, 428).every((b, i) => b === encoded.wire[i])
        && fll.subarray(428).every((b, i) => b === encoded.patches[i]),
    'battle FLL positions the patched party and patch list exactly as RBYBattling expects');

    // ---- buffered transport keeps the adapter queue bounded

    class FlowTransport {
        constructor({ extra = [], extraAfter = Infinity, stopAfterReads = Infinity } = {}) {
            this.available = [];
            this.extra = [...extra];
            this.extraAfter = extraAfter;
            this.written = 0;
            this.delivered = 0;
            this.maxWrite = 0;
            this.maxInFlight = 0;
            this.reads = 0;
            this.stopAfterReads = stopAfterReads;
        }
        async sendCommand() {}
        async writeBytes(bytes) {
            this.maxWrite = Math.max(this.maxWrite, bytes.length);
            this.available.push(...bytes);
            this.written += bytes.length;
            this.maxInFlight = Math.max(this.maxInFlight, this.written - this.delivered);
        }
        async readBytesRaw(maxLength) {
            this.reads++;
            const count = Math.min(29, maxLength, this.available.length);
            const out = this.available.splice(0, count);
            this.delivered += out.length;
            if (this.extra.length && this.delivered >= this.extraAfter) out.push(...this.extra.splice(0));
            return Uint8Array.from(out);
        }
    }

    const flow = new FlowTransport();
    const link = new GbLinkPassive(flow);
    const stream = Uint8Array.from({ length: 2007 }, (_, i) => i & 0xFF);
    const echoed = await link.writeBuffered(stream);
    check(echoed && echoed.every((byte, i) => byte === stream[i]), 'buffered transport returns every byte from the full-duplex stream');
    check(flow.maxWrite <= 56 && flow.maxInFlight <= 900 && flow.written === stream.length,
        `buffered transport stays inside the 56-byte write and 900-byte in-flight limits (${flow.maxWrite}, ${flow.maxInFlight})`);

    const extra = Uint8Array.of(0x11, 0x22);
    const retained = new FlowTransport({ extra, extraAfter: 3 });
    const retainedLink = new GbLinkPassive(retained);
    const first = await retainedLink.writeBuffered(Uint8Array.of(1, 2, 3));
    check(first?.join() === '1,2,3', 'buffered transport consumes only the requested reply bytes');
    check((await retainedLink.exchange(0x33)) === 0x11 && (await retainedLink.exchange(0x33)) === 0x22,
        'reply bytes that arrived after the buffered transfer stay queued for the next exchange');

    const stopped = new FlowTransport({ stopAfterReads: 3 });
    const stoppedLink = new GbLinkPassive(stopped);
    const cancelled = await stoppedLink.writeBuffered(new Uint8Array(2000), () => stopped.reads >= 3);
    check(cancelled === null && stopped.written < 2000, 'buffered transport stops promptly when the run is cancelled');

    const unread = new FlowTransport();
    const unreadLink = new GbLinkPassive(unread);
    await unreadLink.exchange(0x55);
    unreadLink._bytes = [0x44];
    let rejected = false;
    try { await unreadLink.writeBuffered(Uint8Array.of(1)); } catch { rejected = true; }
    check(rejected, 'buffered transport refuses to overwrite unread bytes from an earlier exchange');

    // ---- constructor guardrails

    let error = null;
    try { new bridge.Gen1CartBattle({ gbLink: {}, seed: RED_SEED }); } catch (caught) { error = caught; }
    check(/passive link/i.test(error?.message ?? ''), 'stock battles reject adapters without passive mode');
    error = null;
    try { new bridge.Gen1CartBattle({ gbLink: { passiveLink: {} }, seed: null }); } catch (caught) { error = caught; }
    check(/battle seed/i.test(error?.message ?? ''), 'stock battles reject a missing 3DS session seed');

    // ---- buffered ghost pass, real pass, rematch and index reset

    const cartridge = sampleParty(2, 0x31);
    const threeDs = sampleParty(3, 0x52);
    const afterFirstBattle = (rng) => Uint8Array.of(
        (rng[0] + 1) & 0xFF, (rng[1] + 2) & 0xFF, (rng[2] + 3) & 0xFF, (rng[3] + 4) & 0xFF, (rng[4] + 5) & 0xFF,
        7, ...rng.slice(6),
    );
    const fakeLink = new FakeCartridgeLink({ afterBattleRng: afterFirstBattle, loader: LOADER, payload: P });
    fakeLink._write(0xD158, cartridge);
    const bot = new bridge.Gen1CartBattle({ gbLink: { passiveLink: fakeLink }, seed: RED_SEED });
    const vc = new FakeProtocol(threeDs, bridge.encodeCartridgeParty);
    const gb = new FakeProtocol();
    bot.attach(vc, gb);

    const vcSit = vc.sitToTable();
    const gbSit = gb.sitToTable();
    await vcSit;
    check(vc.sitCalls.length === 1, 'the 3DS waits at the Colosseum table until the cartridge is prepared');
    check(fakeLink.aceSent && fakeLink.loaderInstalled, 'the Game Boy receives ACE and the resident loader');
    check(fakeLink.runtimeTags.at(-1)?.join() === bridge.runtimeTag(RED_SEED).join(),
        'setup receives the current room tag before restoring the party');
    check(gb.p1Random?.length === 10, 'the Game Boy sends the room RNG list as Player 1');
    check(await vc.bufferedBattle(), 'the 3DS completes its first buffered transfer');
    await gbSit;
    check(bot.vcRound?.launched && fakeLink.launches === 1, 'the prepared cartridge launches directly into the first battle');
    check(fakeLink.rngWrites[0]?.join() === initial.join(), 'the first battle gets the initial seed and zero list index');

    await vc.doBattle(true);
    check(bot.vcRound?.vcDone === false, 'the 3DS placeholder pass does not finish the round');
    await gb.doBattle(false);
    await vc.doBattle(false);
    check(bot.vcRound?.vcDone && bot.vcRound?.gbDone, 'the real buffered pass finishes a round only after both games return');

    const rematchVcSit = vc.sitToTable();
    await tick();
    check(bot.vcRound.number === 1, 'a second sit moves to the next round');
    const rematchGbSit = gb.sitToTable();
    await rematchVcSit;
    check(await vc.bufferedBattle(), 'the 3DS completes the rematch buffered transfer');
    await rematchGbSit;
    const resumedWrite = fakeLink.rngWrites.at(-1);
    check(resumedWrite?.slice(0, 5).join() === '121,88,55,22,5' && resumedWrite?.[5] === 0
        && resumedWrite?.slice(6).join() === seedBytes.join(),
    'a rematch keeps the continued LCG state and resets the RNG list index to zero');
    await vc.doBattle(false);
    await gb.doBattle(false);
    check(vc.bufferedCalls === 2, 'the 3DS completes its ghost and real buffered passes for each battle');

    gb.lastRandom = Uint8Array.from(gb.random);
    const randomEcho = await gb.readSection(0, gb.random, true);
    const partyEcho = await gb.readSection(1, threeDs, true);
    const patchEcho = await gb.readSection(2, Uint8Array.from({ length: 197 }, (_, i) => i), true);
    check(randomEcho.join() === gb.random.join() && partyEcho.join() === cartridge.join()
        && patchEcho.join() === bot.gbRound.gbcPatches.join(),
    'the Game Boy protocol receives cartridge bytes without a second serial block pass');
    check(gb.fedSections[1].join() === threeDs.join(), 'the Game Boy protocol queues the 3DS party for BFL verification');

    // ---- interrupted setup restores the Hall of Fame and returns to the Trade Center

    const abortLink = new FakeCartridgeLink({ loader: LOADER, payload: P });
    abortLink._write(0xD158, cartridge);
    const abortBot = new bridge.Gen1CartBattle({ gbLink: { passiveLink: abortLink }, seed: RED_SEED });
    const abortVc = new FakeProtocol(threeDs, bridge.encodeCartridgeParty);
    const abortGb = new FakeProtocol();
    let peerFllReady;
    const peerFll = new Promise((resolve) => { peerFllReady = resolve; });
    let storedFll = null;
    Object.defineProperty(abortVc, 'storedPeerFll', {
        get: () => storedFll,
        set: (value) => { storedFll = value; peerFllReady(); },
    });
    abortBot.attach(abortVc, abortGb);
    const abortedSit = abortGb.sitToTable().catch((caught) => caught);
    await peerFll;
    await tick();
    await abortBot.stop();
    const stopError = await abortedSit;
    check(stopError?.isStop === true && abortBot.closed, 'stopping before launch ends the pending cartridge sit as a stop');
    check(abortLink.execs.at(-1) === 0xC6E8, 'interrupted setup executes the rollback routine');
    const exitImage = abortLink.wram.slice(0xC6E8 - 0xC000, 0xC6E8 - 0xC000 + EXIT.length - 1);
    check(exitImage.every((byte, i) => byte === EXIT[i + 1]), 'rollback installs the complete exit routine');
    const rollbackMeta = abortLink.wram.slice(0xC8D8 - 0xC000, 0xC8D8 - 0xC000 + 10);
    check(rollbackMeta.join() === initial.join(), 'rollback hands the exit routine the current room metadata');
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
    let failures = 0;
    let checks = 0;
    await testGen1CartBattle((ok, what) => {
        checks++;
        if (!ok) {
            failures++;
            console.log('FAIL', what);
        }
    });
    console.log(failures ? `${failures} FAILED` : `all Gen 1 cartridge battle tests pass (${checks} checks)`);
    process.exitCode = failures ? 1 : 0;
}
