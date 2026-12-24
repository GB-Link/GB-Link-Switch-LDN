/**
 * Stock Gen 1 battle support for the 3DS Virtual Console.
 *
 * The 3DS runs the Virtual Console's own Gen 1 RNG (seeded once per wireless
 * session). A stock cartridge normally uses the ten numbers exchanged at the
 * Cable Club, which cannot reproduce that generator. This module bootstraps
 * the stock cartridge from its Colosseum table, loads a resident RAM loader,
 * installs a banked battle overlay in unused SRAM tails, and starts the battle
 * against the party read from the 3DS. The overlay
 * replaces every BattleRandom path with the VC generator and saves the
 * ten-byte RNG metadata for rematches in the same session.
 *
 * Supported cartridges: the stock Gen 1 releases and revisions catalogued in
 * Gen1BattlePayload.js. The cartridge's own ROM checksum is checked during ACE
 * delivery before any cartridge-specific payload is sent.
 */

import {
    GEN1_BATTLE_PAYLOADS as PAYLOADS,
    GEN1_COLOSSEUM_PROFILES,
    GEN1_UNIVERSAL_LOADER,
    UNIVERSAL,
} from './Gen1BattlePayload.js?v=112';
import { RBYUtils } from './RBYUtils.js?v=108';

const FD = 0xFD;
const NO_INPUT = 0xFE;
const PARTY_LENGTH = 418;
const PATCH_LENGTH = 0xC5;
const RNG_META_LENGTH = 10;
const ACK_BYTES = 48;
const STOP_POLL_MS = 25;
const ABORT_WAIT_MS = 2500;

const LANGUAGE_KEYS = { 1: 'ja', 2: 'en', 3: 'fr', 4: 'it', 5: 'de', 7: 'es' };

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

const repeat = (byte, length) => new Uint8Array(length).fill(byte);

const sum16 = (bytes) => {
    let sum = 0;
    for (const byte of bytes) sum = (sum + byte) & 0xFFFF;
    return sum;
};

const u16 = (value) => [value & 0xFF, (value >> 8) & 0xFF];

/** A command phase as the Gen 1 `Serial_ExchangeBytes` preamble expects it. */
const exchangeBytes = (bytes) => concat(Uint8Array.of(FD), Uint8Array.from(bytes));

/**
 * The exact host stream Poke Transporter GB sends to start the universal ACE
 * payload, recover its cartridge checksum, and start the resident loader.
 * Kept as a builder so tests can inspect both halves.
 */
export function buildAcePrefix() {
    return concat(
        repeat(0x00, 4),
        repeat(FD, 8),
        UNIVERSAL,
        repeat(0x00, 4),
        repeat(FD, 4),
        repeat(0x01, 3),
        Uint8Array.of(0x00),
    );
}

/**
 * Build the three normal Gen 1 Colosseum sections whose peer-party payload
 * carries the language-family ACE trigger.  The leading FD lets the stock
 * Serial_ExchangeBytes leave its ignore-preamble loop; the second group is the
 * section preamble the cartridges themselves expect.
 */
export function buildColosseumBlock(profile) {
    if (!profile || !profile.party || profile.party.length !== profile.rawLength) {
        throw new Error('The Colosseum trigger party is incomplete.');
    }
    const wire = Uint8Array.from(profile.party);
    const patches = new Uint8Array(PATCH_LENGTH);
    RBYUtils.createPatchesData(wire, patches, false);
    const party = colosseumPartyForCartridge(wire, profile);
    return concat(
        Uint8Array.of(FD), repeat(FD, 7), repeat(0x11, 10),
        Uint8Array.of(FD), repeat(FD, 6), party,
        Uint8Array.of(FD), repeat(FD, 3), patches,
    );
}

/** Compress a normalized trigger wire into the bytes a Japanese link receives. */
export function colosseumPartyForCartridge(wire, profile) {
    if (!wire || wire.length !== 418 || !profile || typeof profile.cartridgeLength !== 'number') {
        throw new Error('The Colosseum trigger wire is incomplete.');
    }
    if (profile.trainerNameLength === 11 && profile.monsterNameLength === 11) {
        if (profile.cartridgeLength !== wire.length) throw new Error('The Western trigger length is inconsistent.');
        return Uint8Array.from(wire);
    }
    if (profile.trainerNameLength !== 6 || profile.monsterNameLength !== 6
        || profile.cartridgeLength !== 353) {
        throw new Error('Unsupported cartridge name layout in the Colosseum trigger.');
    }
    const out = new Uint8Array(profile.cartridgeLength);
    out.set(wire.subarray(0, 5), 0);
    out[5] = wire[10];
    out.set(wire.subarray(11, 283), 6);
    let at = 278;
    for (const base of [283, 349]) {
        for (let i = 0; i < 6; i++) {
            const from = base + i * 11;
            out.set(wire.subarray(from, from + 5), at);
            at += 5;
            out[at++] = wire[from + 10];
        }
    }
    out.set(wire.subarray(415, 418), at);
    at += 3;
    if (at !== out.length) throw new Error('The Japanese trigger party has the wrong length.');
    return out;
}

/** Confirms the cartridge-specific payload from the ACE checksum exchange. */
export function identifyAceRom(replies) {
    if (!replies || replies.length < 8) return null;
    const end = replies.length;
    const begin = Math.max(0, end - 24);
    for (let at = end - 3; at >= begin; at--) {
        const hi = replies[at];
        const lo = replies[at + 1];
        const safety = replies[at + 2];
        const checksum = (hi << 8) | lo;
        const payload = PAYLOADS[checksum];
        if (payload && safety === ((hi + lo) & 0x7F)) {
            return { checksum, name: payload.name, payload };
        }
    }
    return null;
}

/** First RNG metadata for a room: 40-bit LCG state, index, then the room seed tag. */
export function initialRngMetadata(seed) {
    const value = seed >>> 0;
    const seedBytes = Uint8Array.of(value & 0xFF, (value >>> 8) & 0xFF, (value >>> 16) & 0xFF, (value >>> 24) & 0xFF);
    const state = new Uint8Array(RNG_META_LENGTH);
    state.set(seedBytes, 0);
    state.set(seedBytes, 6);
    return state;
}

/** True when saved metadata belongs to this room seed. */
export function rngMetadataMatches(metadata, seed) {
    if (!metadata || metadata.length !== RNG_META_LENGTH) return false;
    const value = seed >>> 0;
    return metadata[6] === (value & 0xFF)
        && metadata[7] === ((value >>> 8) & 0xFF)
        && metadata[8] === ((value >>> 16) & 0xFF)
        && metadata[9] === ((value >>> 24) & 0xFF);
}

/**
 * Continue a matching saved LCG state into a new battle. The 3DS grows its
 * five-byte state across battles in a room, but each battle's original RNG
 * list index starts at zero.
 */
export function rngMetadataForBattle(saved, seed) {
    const fresh = initialRngMetadata(seed);
    const state = rngMetadataMatches(saved, seed) ? Uint8Array.from(saved) : fresh;
    state.set(fresh.subarray(6), 6);
    state[5] = 0;
    return state;
}

/** The room seed Setup compares with a post-battle party backup. */
export function runtimeTag(seed) {
    const value = seed >>> 0;
    return Uint8Array.of(value & 0xFF, (value >>> 8) & 0xFF, (value >>> 16) & 0xFF, (value >>> 24) & 0xFF);
}

const PARTY_HEADER_LENGTH = 1 + 7 + 6 * 44;

function normalizedName(raw, at, length) {
    const out = new Uint8Array(11).fill(0x50);
    if (length === 11) {
        out.set(raw.subarray(at, at + 11));
        return out;
    }
    if (length !== 6) throw new Error(`Unsupported Gen 1 name length ${length}.`);
    out.set(raw.subarray(at, at + 5), 0);
    out[10] = raw[at + 5] ?? 0x50;
    return out;
}

function cartridgeName(wire, at, length) {
    const out = new Uint8Array(length).fill(0x50);
    if (length === 11) {
        out.set(wire.subarray(at, at + 11));
        return out;
    }
    out.set(wire.subarray(at, at + 5));
    out[5] = wire[at + 10] ?? 0x50;
    return out;
}

/**
 * Normalize the trainer name and party stored in cartridge WRAM into the
 * 418-byte wire layout used by RBY's link protocol. Japanese names are six
 * bytes in WRAM but occupy eleven-byte slots in the normalized wire image;
 * the five filler bytes in positions 5-9 are omitted when speaking to a JP
 * game.
 */
export function cartridgePartyToWire(trainerName, partyData, trainerNameLength, monsterNameLength = trainerNameLength) {
    if (!trainerName || trainerName.length !== trainerNameLength) {
        throw new Error(`The cartridge trainer name is not ${trainerNameLength} bytes.`);
    }
    if (!partyData || partyData.length < 8 + 6 * 44) {
        throw new Error('The cartridge party is incomplete.');
    }
    const expected = PARTY_HEADER_LENGTH + 12 * monsterNameLength;
    if (partyData.length !== expected) {
        throw new Error(`The cartridge party is not ${expected} bytes.`);
    }
    const wire = new Uint8Array(PARTY_LENGTH);
    wire.set(normalizedName(trainerName, 0, trainerNameLength), 0);
    wire.set(partyData.subarray(0, PARTY_HEADER_LENGTH), 11);
    const otAt = PARTY_HEADER_LENGTH;
    const nickAt = otAt + 6 * monsterNameLength;
    for (let i = 0; i < 6; i++) {
        wire.set(normalizedName(partyData, otAt + i * monsterNameLength, monsterNameLength), 283 + i * 11);
        wire.set(normalizedName(partyData, nickAt + i * monsterNameLength, monsterNameLength), 349 + i * 11);
    }
    return wire;
}

/**
 * Convert a normalized 418-byte peer party into the exact buffer launch.asm
 * copies into this cartridge's WRAM. Japanese cartridges need six-byte names
 * and do not have space for the last three padding bytes of the wire record.
 */
export function wirePartyForCartridge(raw, payload) {
    if (!raw || raw.length !== PARTY_LENGTH) throw new Error('The 3DS party is not 418 bytes.');
    const expected = 11 + payload.partyDataLength;
    if (payload.serialPartyWriteLength !== expected || payload.serialPartyWriteLength > PARTY_LENGTH) {
        throw new Error(`The ${payload.name} cartridge party does not fit its serial buffer.`);
    }
    const out = new Uint8Array(expected);
    if (payload.trainerNameLength === 11 && payload.monsterNameLength === 11) {
        out.set(raw.subarray(0, expected), 0);
        return out;
    }
    if (payload.trainerNameLength !== 6 || payload.monsterNameLength !== 6) {
        throw new Error(`Unsupported cartridge name layout for ${payload.name}.`);
    }
    out.set(cartridgeName(raw, 0, 6), 0);
    out.fill(0x50, 6, 11);
    out.set(raw.subarray(11, 11 + PARTY_HEADER_LENGTH), 11);
    const otOut = 11 + PARTY_HEADER_LENGTH;
    const nickOut = otOut + 6 * 6;
    for (let i = 0; i < 6; i++) {
        out.set(cartridgeName(raw, 283 + i * 11, 6), otOut + i * 6);
        out.set(cartridgeName(raw, 349 + i * 11, 6), nickOut + i * 6);
    }
    return out;
}

/** Makes the wire party and patch sections for FLL1 from a decoded 418-byte party. */
export function encodeCartridgeParty(raw) {
    if (!raw || raw.length !== PARTY_LENGTH) throw new Error('The cartridge party is not 418 bytes.');
    const wire = Uint8Array.from(raw);
    const patches = new Uint8Array(PATCH_LENGTH);
    RBYUtils.createPatchesData(wire, patches, false);
    return { wire, patches };
}

export function buildPartyFll(raw) {
    const { wire, patches } = encodeCartridgeParty(raw);
    const fll = new Uint8Array(10 + wire.length + patches.length);
    // The random section in FLL1 is ignored by buffered P1/P2 battle setup; P1R carries it.
    fll.set(wire, 10);
    fll.set(patches, 10 + wire.length);
    return fll;
}

/** Decoded own party from a completed buffered battle setup. */
export function decodeProtocolParty(protocol) {
    const sections = protocol.ownPokemon.createTradingData(protocol.SPECIAL_SECTIONS_LEN);
    const raw = Uint8Array.from(sections[1]);
    RBYUtils.applyPatches(raw, sections[2], false);
    return raw;
}

const validPartyCount = (raw) => raw && raw.length === PARTY_LENGTH && raw[11] >= 1 && raw[11] <= 6;

/**
 * Orchestrates the payload around two normal RBYBattling instances. Both games
 * sit at the Colosseum table; the stock cartridge's own text engine triggers
 * the loader, and the cartridge is launched directly into battle once the
 * 3DS party is available. After that, the ordinary buffered action relay
 * carries each turn.
 */
export class Gen1CartBattle {
    constructor({
        gbLink,
        seed,
        session = null,
        language = 2,
        entry = 'colosseum',
        stopped = () => false,
        onStatus = null,
        log = () => {},
    }) {
        if (!gbLink?.passiveLink) {
            throw new Error('Stock Gen 1 battles need the GB-Link passive link (firmware 3.0 or newer).');
        }
        if (seed === null || seed === undefined) {
            throw new Error('The GB-Link board did not report the virtual session battle seed.');
        }
        if (entry !== 'colosseum' && entry !== 'trade') {
            throw new Error(`Unsupported Gen 1 cartridge battle entry ${entry}.`);
        }
        this.passive = gbLink.passiveLink;
        this.seed = seed >>> 0;
        this.session = session;
        this.language = language;
        this.entry = entry;
        this.externalStopped = stopped;
        this.onStatus = onStatus;
        this.log = log;
        this.vc = null;
        this.gb = null;
        this.round = null;
        this.vcRound = null;
        this.gbRound = null;
        this.pendingSetupRound = null;
        this.closed = false;
        this.abortingUntil = 0;
        this.payload = null;
        this.colosseumProfile = null;
    }

    _stopped() {
        if (this.abortingUntil && Date.now() < this.abortingUntil) return false;
        return this.closed || this.externalStopped() || Boolean(this.vc?.stopTrade || this.gb?.stopTrade);
    }

    _status(side, headline, hint = '', tone = '') {
        this.onStatus?.(side, { headline, hint, tone });
    }

    _makeRound(number) {
        let releaseGate;
        let resolveParty;
        let rejectParty;
        let resolveNext;
        const round = {
            number,
            vcUsed: false,
            gbUsed: false,
            vcDone: false,
            gbDone: false,
            vcGate: new Promise((resolve) => { releaseGate = resolve; }),
            vcParty: new Promise((resolve, reject) => { resolveParty = resolve; rejectParty = reject; }),
            next: new Promise((resolve) => { resolveNext = resolve; }),
            revealVcGate: () => releaseGate(),
            giveVcParty: (party) => resolveParty(party),
            failVcParty: (error) => rejectParty(error),
            resolveNext: (next) => resolveNext(next),
        };
        return round;
    }

    async _takeRound(side) {
        if (!this.round) this.round = this._makeRound(0);
        while (this.round[`${side}Used`]) this.round = await this.round.next;
        this.round[`${side}Used`] = true;
        return this.round;
    }

    _finishSide(round, side) {
        if (!round || round[`${side}Done`]) return;
        round[`${side}Done`] = true;
        if (!(round.vcDone && round.gbDone)) return;
        // The overlay's exit routine returns the cartridge to the room and
        // clears the interrupted-battle marker, so only a round that never
        // reached battle is eligible for rollback below.
        if (this.pendingSetupRound === round) this.pendingSetupRound = null;
        round.resolveNext(this._makeRound(round.number + 1));
    }

    /** Attach the cartridge-specific gates to already-constructed RBYBattling instances. */
    attach(vcProtocol, gbProtocol) {
        this.vc = vcProtocol;
        this.gb = gbProtocol;
        if (gbProtocol.language !== undefined) this.language = gbProtocol.language;
        if (this.entry === 'colosseum') {
            const key = LANGUAGE_KEYS[this.language];
            this.colosseumProfile = GEN1_COLOSSEUM_PROFILES[key] ?? null;
            if (!this.colosseumProfile) {
                throw new Error('The Game Boy language has no Gen 1 Colosseum trigger.');
            }
        }

        const vcSit = vcProtocol.sitToTable.bind(vcProtocol);
        const vcBuffered = vcProtocol.bufferedBattle.bind(vcProtocol);
        const vcDoBattle = vcProtocol.doBattle.bind(vcProtocol);
        const gbSit = gbProtocol.sitToTable.bind(gbProtocol);
        const gbRead = gbProtocol.readSection.bind(gbProtocol);
        const gbDoBattle = gbProtocol.doBattle.bind(gbProtocol);
        const gbRandom = gbProtocol.getRandomBattle.bind(gbProtocol);
        const gbSendP1 = gbProtocol.sendP1RandomData.bind(gbProtocol);
        this._gbRandom = gbRandom;
        this._gbSendP1 = gbSendP1;

        vcProtocol.sitToTable = async (initialSending = 0) => {
            if (!this.vcRound || this.vcRound.vcDone) this.vcRound = await this._takeRound('vc');
            const round = this.vcRound;
            await round.vcGate;
            return vcSit(initialSending);
        };

        gbProtocol.sitToTable = async () => {
            if (!this.gbRound || this.gbRound.gbDone) this.gbRound = await this._takeRound('gb');
            const round = this.gbRound;
            await this._prepareCartridge(round);
            return true;
        };

        vcProtocol.bufferedBattle = async () => {
            const round = this.vcRound;
            try {
                const valid = await vcBuffered();
                const party = decodeProtocolParty(vcProtocol);
                if (validPartyCount(party)) round?.giveVcParty(party);
                else if (valid) throw new Error('The 3DS party could not be decoded.');
                return valid;
            } catch (error) {
                round?.failVcParty(error);
                throw error;
            }
        };

        gbProtocol.readSection = async (index, dataToSend, skipSync) => {
            const round = this.gbRound;
            if (!round) return gbRead(index, dataToSend, skipSync);
            if (index === 0) {
                const random = new Uint8Array(gbProtocol.lastRandom || []);
                gbProtocol.fedSections[0] = random;
                return random;
            }
            if (index === 1) {
                gbProtocol.fedSections[1] = Uint8Array.from(dataToSend || []);
                return Uint8Array.from(round.gbcRaw);
            }
            if (index === 2) {
                gbProtocol.fedSections[2] = Uint8Array.from(dataToSend || []);
                return Uint8Array.from(round.gbcPatches);
            }
            return gbRead(index, dataToSend, skipSync);
        };

        gbProtocol.getRandomBattle = async () => {
            if (this.gbRound?.randomList) return new Uint8Array(this.gbRound.randomList);
            return gbRandom();
        };
        // P1R is sent before the VC protocol waits for it; its normal setup branch
        // must not send it a second time.
        gbProtocol.sendP1RandomData = () => {};

        vcProtocol.doBattle = async (close = false) => {
            const round = this.vcRound;
            try {
                return await vcDoBattle(close);
            } finally {
                // The first buffered pass is the protocol's placeholder party; only
                // the real pass (close === false) finishes this room's round.
                if (!close) this._finishSide(round, 'vc');
            }
        };

        gbProtocol.doBattle = async (close = false) => {
            const round = this.gbRound;
            try {
                return await gbDoBattle(close);
            } finally {
                this._finishSide(round, 'gb');
            }
        };

        return this;
    }

    async _waitFor(promise) {
        let settled = false;
        let value;
        let failure = null;
        promise.then((result) => { settled = true; value = result; }, (error) => { settled = true; failure = error; });
        while (!settled) {
            if (this._stopped()) throw Object.assign(new Error('Gen 1 battle stopped'), { isStop: true });
            await new Promise((resolve) => setTimeout(resolve, STOP_POLL_MS));
        }
        if (failure) throw failure;
        return value;
    }

    async _stream(bytes, stopped = () => this._stopped()) {
        const replies = await this.passive.writeBuffered(bytes, stopped);
        if (!replies) throw Object.assign(new Error('Gen 1 battle stopped'), { isStop: true });
        return replies;
    }

    async _selectSram(bank, payload = this.payload) {
        const command = Uint8Array.of(FD, 0, payload.sramEnableValue, bank & 0xFF, 0, 0);
        await this._stream(command);
    }

    async _writeMemory(address, data) {
        const bytes = Uint8Array.from(data);
        const [aLo, aHi] = u16(address);
        const [lLo, lHi] = u16(bytes.length);
        const header = Uint8Array.of(FD, 1, aLo, aHi, lLo, lHi);
        const payload = exchangeBytes(bytes);
        const status = exchangeBytes([0, 0, 0, 0, 0]);
        const replies = await this._stream(concat(header, payload, status));
        const statusAt = header.length + payload.length;
        const result = replies.subarray(statusAt + 2, statusAt + 6);
        const checksum = result[1] | (result[2] << 8);
        if (result.length !== 4 || result[0] !== 0 || checksum !== sum16(bytes)) {
            throw new Error(`The cartridge rejected a write to $${address.toString(16).padStart(4, '0')}.`);
        }
        return result;
    }

    async _readMemory(address, length) {
        const [aLo, aHi] = u16(address);
        const [lLo, lHi] = u16(length);
        const header = Uint8Array.of(FD, 2, aLo, aHi, lLo, lHi);
        // Serial_ExchangeBytes stores one reply after the initial FD and one
        // trailing transfer; `length + 1` further zeros also keep the cartridge
        // clocking until the last requested byte has arrived.
        const fillers = concat(Uint8Array.of(FD), repeat(0x00, length + 1));
        const replies = await this._stream(concat(header, fillers));
        return Uint8Array.from(replies.subarray(header.length + 2, header.length + 2 + length));
    }

    async _exec(address) {
        const [aLo, aHi] = u16(address);
        await this._stream(Uint8Array.of(FD, 3, aLo, aHi, 0, 0));
    }

    async _installLoader(payload) {
        const sequence = concat(payload.loader, repeat(NO_INPUT, ACK_BYTES));
        await this._stream(sequence);
    }

    async _prepareCartridge(round) {
        const colosseum = this.entry === 'colosseum';
        this._status('gb', colosseum ? 'Sit at the battle table on the Game Boy' : 'Go to the trade table on the Game Boy',
            colosseum
                ? 'In the Colosseum, sit at the battle table and press A. Both games use the colosseum table.'
                : 'In the Trade Center, sit at the trade table and press A. Keep the Game Boy on the Please wait screen.', 'active');
        this._status('vc', 'Sit at the battle table on the 3DS',
            'The 3DS stays in the Colosseum while the stock cartridge receives its code.', 'active');

        const passive = this.passive;
        await passive.setIdleByte(NO_INPUT);
        await passive.restart();

        // The table's first sync is 0x60; the cart then sends FD at its block
        // preamble, where the ACE stream starts.
        for (;;) {
            const answer = await passive.exchange(0x60, () => this._stopped());
            if (answer === null) throw Object.assign(new Error('Gen 1 battle stopped'), { isStop: true });
            if (answer === FD) break;
        }

        let rom;
        let payload;
        if (colosseum) {
            if (!this.colosseumProfile) {
                throw new Error('The Game Boy language has no Gen 1 Colosseum trigger.');
            }
            await this._stream(buildColosseumBlock(this.colosseumProfile));
            this._status('gb', 'Installing the RNG bridge…', 'Keep the Game Boy in the Colosseum.', 'active');
            await this._stream(concat(GEN1_UNIVERSAL_LOADER, repeat(NO_INPUT, ACK_BYTES)));
            const checksumBytes = await this._readMemory(0x014E, 2);
            const checksum = (checksumBytes[0] << 8) | checksumBytes[1];
            payload = PAYLOADS[checksum];
            if (!payload) {
                throw new Error('This cartridge ROM is not supported by the Gen 1 battle payload. Reset the cartridge to cancel it.');
            }
            const expectedLanguage = LANGUAGE_KEYS[this.language];
            if (payload.language !== expectedLanguage) {
                throw new Error(`The cartridge is ${payload.language.toUpperCase()}, but the Game Boy language was set to ${expectedLanguage.toUpperCase()}.`);
            }
            rom = { checksum, name: payload.name, payload };
        } else {
            const aceReplies = await this._stream(buildAcePrefix());
            rom = identifyAceRom(aceReplies);
            if (!rom) {
                throw new Error('This cartridge ROM is not supported by the Gen 1 battle payload. Reset the cartridge to cancel it.');
            }
            payload = rom.payload;
            await this._installLoader(payload);
        }
        this.payload = payload;
        round.payload = payload;
        this.log(`stock cartridge identified as ${rom.name}`);
        round.rom = rom;

        // Read saved metadata before setup consumes the matching healed-party
        // backup for a same-room rematch.
        await this._selectSram(payload.rngMetadataSaveBank, payload);
        const saved = await this._readMemory(payload.rngMetadataSaveAddress, RNG_META_LENGTH);
        const state = rngMetadataForBattle(saved, this.seed);
        round.rngMetadata = state;

        // setup.asm compares this tag with the healed-party backup left by a
        // prior battle in the same room. A first visit restores from the save.
        await this._selectSram(0, payload);
        await this._writeMemory(payload.runtimeTagAddress, runtimeTag(this.seed));

        // setup.asm restores the clean WRAM image written by the receptionist,
        // records the interrupted-battle marker in the unused SRAM tail, and
        // returns to the loader without changing the save or Hall of Fame.
        await this._writeMemory(payload.setupAddress, payload.setup.slice(1));
        await this._writeMemory(payload.setupMapAddress,
            Uint8Array.of(colosseum ? 0xF0 : 0xEF));
        await this._exec(payload.setupAddress);
        this.pendingSetupRound = round;

        await this._selectSram(0, payload);
        const trainerName = await this._readMemory(payload.enemyPartyAddress, payload.trainerNameLength);
        const partyData = await this._readMemory(payload.partyDataStartAddress, payload.partyDataLength);
        const gbcRaw = cartridgePartyToWire(
            trainerName,
            partyData,
            payload.trainerNameLength,
            payload.monsterNameLength,
        );
        if (!validPartyCount(gbcRaw)) throw new Error('The Game Boy party could not be read (needed 1–6 Pokémon).');
        round.gbcRaw = gbcRaw;
        const { patches } = encodeCartridgeParty(gbcRaw);
        round.gbcPatches = patches;

        // The two buffered battle state machines need the same P1R random list.
        // The cartridge RNG itself is seeded from the 3DS session seed, so this
        // list only feeds BFL verification and the 3DS's ignored list buffer.
        const randomList = await this._gbRandom();
        if (!randomList || randomList.length !== 10) throw new Error('The battle room did not supply its random list.');
        round.randomList = Uint8Array.from(randomList);
        this.gbRound = round;
        this._gbSendP1(round.randomList);

        this.vc.storedPeerFll = buildPartyFll(gbcRaw);
        this._status('gb', 'Game Boy is waiting for the 3DS',
            'The garbled Colosseum text is expected. Keep the Game Boy here while the 3DS opens and leaves its placeholder battle.', 'active');
        this._status('vc', 'Sit at the battle table on the 3DS',
            'The 3DS opens a placeholder battle first. Pick any action, then RUN/FLEE to continue.', 'active');
        round.revealVcGate();

        const threeDsRaw = await this._waitFor(round.vcParty);
        if (!validPartyCount(threeDsRaw)) throw new Error('The 3DS party could not be prepared for the cartridge.');
        round.threeDsRaw = threeDsRaw;

        this._status('vc', 'Starting the battle…', 'The stock cartridge is loading the synchronized battle code.', 'active');
        this._status('gb', 'Starting the battle…', '', 'active');
        try {
            // The overlay is split across the unused tails of all four SRAM
            // banks. The Hall of Fame, main save and PC boxes are never mapped
            // by these writes.
            for (const part of payload.overlayBanks) {
                await this._selectSram(part.bank, payload);
                const bytes = payload.overlay.subarray(part.offset, part.offset + part.length);
                await this._writeMemory(part.address, bytes);
            }
            await this._selectSram(payload.rngStateBank, payload);
            await this._writeMemory(payload.rngStateAddress, round.rngMetadata);
            await this._writeMemory(payload.exitRuntimeAddress, payload.exit.slice(1));
            await this._writeMemory(
                payload.serialEnemyPartyAddress,
                wirePartyForCartridge(threeDsRaw, payload),
            );
            await this._writeMemory(payload.launchAddress, payload.launch.slice(1));
            await this._selectSram(payload.overlayEntryBank, payload);
            await this._exec(payload.launchAddress);
        } catch (error) {
            // Leave cleanup to stop(); the loader is still resident.
            throw error;
        }
        round.launched = true;
        if (this.pendingSetupRound === round) this.pendingSetupRound = null;
        this._status('vc', 'In battle', 'Choose moves on the 3DS; the Game Boy chooses on its own screen.', 'good');
        this._status('gb', 'In battle', 'Choose moves on the Game Boy.', 'good');
    }

    /**
     * Best-effort cleanup if a setup-installed cartridge is stopped before the
     * battle launcher runs. The exit routine returns cleanly to the Trade
     * Center without writing to the main save, PC boxes or Hall of Fame.
     */
    async _abortBeforeBattle(round) {
        const deadline = Date.now() + ABORT_WAIT_MS;
        this.abortingUntil = deadline;
        const meta = round?.rngMetadata || initialRngMetadata(this.seed);
        const payload = round?.payload || this.payload;
        if (!payload) throw new Error('No cartridge payload has been selected.');
        try {
            await this._selectSram(0, payload);
            // The exit routine copies its metadata from the per-variant WRAM
            // scratch slot filled by the overlay entry or this rollback path.
            await this._writeMemory(payload.runtimeStateScratchAddress, meta);
            await this._writeMemory(payload.exitRuntimeAddress, payload.exit.slice(1));
            await this._exec(payload.exitRuntimeAddress);
            this.log('cleaned up the cartridge battle state after an interrupted setup');
        } finally {
            this.abortingUntil = 0;
            this.pendingSetupRound = null;
        }
    }

    /** Called when the run ends. Never interrupts a battle already launched; its exit routine returns to the room. */
    async stop() {
        this.closed = true;
        const round = this.pendingSetupRound;
        if (!round || round.launched || !this.passive) return;
        try {
            await this._abortBeforeBattle(round);
        } catch (error) {
            this.log(`could not clean up the cartridge automatically: ${error.message}`);
        }
    }
}

