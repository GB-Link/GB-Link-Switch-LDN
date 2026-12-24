// Tests for the stock-cartridge Gen 1 battle bridge; no hardware:
// node web/tests/gen1-cart-battle.mjs (also run by web/tests/run.mjs)

import { createHash } from 'node:crypto';
import { pathToFileURL } from 'node:url';

const FD = 0xFD;
const NO_INPUT = 0xFE;
const RED_SEED = 0x12345678;
const EXPECTED_OVERLAY_SHA256 = '46567d1df33b4b258736fb6e9b15d84cbdcbf9829a39f6dd6e745cd050c5bdb6';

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
    constructor({ afterBattleRng = null, loader, payload, checksum = payload.checksum }) {
        this.loader = loader;
        this.payload = payload;
        this.checksum = checksum;
        this.passive = true;
        this.ready = false;
        this.bank = 0;
        this.sram = Array.from({ length: 4 }, () => new Uint8Array(0x2000));
        this.wram = new Uint8Array(0x2000);
        this.afterBattleRng = afterBattleRng;
        this.aceSent = false;
        this.colosseumBlocks = [];
        this.loaderInstalled = false;
        this.execs = [];
        this.rngWrites = [];
        this.exitWrites = [];
        this.overlayWrites = [];
        this.serialPartyWrites = [];
        this.runtimeTags = [];
        this.setupMaps = [];
        this.commands = [];
        this.setupExecuted = false;
        this.launches = 0;
        this.execBank = null;
    }

    async setIdleByte() {}
    async restart() {}

    async exchange(byte) {
        if (byte !== 0x60) throw new Error(`unexpected table sync ${byte.toString(16)}`);
        return FD;
    }

    _read(address, length) {
        if (address === 0x014E) {
            return Uint8Array.of((this.checksum >> 8) & 0xFF, this.checksum & 0xFF).slice(0, length);
        }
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

        if (bytes[0] === FD && (bytes.length === 644 || bytes.length === 579)) {
            this.colosseumBlocks.push(Uint8Array.from(bytes));
            replies.fill(0x00);
            return replies;
        }
        if (bytes.length === 660) {
            this.aceSent = true;
            const hi = (this.checksum >> 8) & 0xFF;
            const lo = this.checksum & 0xFF;
            replies.set([hi, lo, (hi + lo) & 0x7F], replies.length - 3);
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
            const overlayPart = this.payload.overlayBanks?.find((part) => (
                part.bank === this.bank && part.address === address && part.length === length
            ));
            if (overlayPart) {
                this.overlayWrites.push({ bank: this.bank, address, data: Uint8Array.from(payload) });
            }
            if (address === this.payload.rngStateAddress) this.rngWrites.push(Uint8Array.from(payload));
            if (address === this.payload.exitRuntimeAddress) this.exitWrites.push(Uint8Array.from(payload));
            if (address === this.payload.serialEnemyPartyAddress) this.serialPartyWrites.push(Uint8Array.from(payload));
            if (address === this.payload.runtimeTagAddress) this.runtimeTags.push(Uint8Array.from(payload));
            if (address === this.payload.setupMapAddress) this.setupMaps.push(Uint8Array.from(payload));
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
            this.execBank = this.bank;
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
    constructor(party = null, encodeParty = null, language = 2) {
        this.SPECIAL_SECTIONS_LEN = [10, 418, 197];
        this.language = language;
        this.stopTrade = false;
        this.sitCalls = [];
        this.bufferedCalls = 0;
        this.bufferedResult = true;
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
    async bufferedBattle() { this.bufferedCalls++; return this.bufferedResult; }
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
    const { meetAtLinkMenu } = await import('../js/vc/cable-club.js');
    const { VcGame } = await import('../src/services/VcGame.js');
    const { loadTrade } = await import('../js/vc/side.js');
    const catalogue = payload.GEN1_BATTLE_PAYLOADS;
    const { UNIVERSAL, GEN1_UNIVERSAL_LOADER, GEN1_COLOSSEUM_PROFILES } = payload;
    const P = Object.values(catalogue).find((variant) => variant.id === 'red_en');
    const tradeModules = await loadTrade();
    check(tradeModules.meetAtLinkMenu === meetAtLinkMenu
        && typeof tradeModules.enterRbyCableClub === 'function'
        && typeof tradeModules.enterVcCableClub === 'function'
        && typeof tradeModules.linkMenuChoice === 'function',
    'the page-side loader resolves the Gen 1 room-menu coordinator and Cable Club helpers');
    const writeVariantCartridge = (link, variant, raw) => {
        const serialized = bridge.wirePartyForCartridge(raw, variant);
        link._write(variant.enemyPartyAddress, serialized.subarray(0, variant.trainerNameLength));
        link._write(variant.partyDataStartAddress, serialized.subarray(11, 11 + variant.partyDataLength));
        return serialized;
    };
    check(P && Object.keys(catalogue).length === 24, 'generated catalogue contains all 24 Gen 1 variants');
    const { loader: LOADER, setup: SETUP, launch: LAUNCH, exit: EXIT, overlay: OVERLAY, colosseum: COLOSSEUM } = P;
    const LANGUAGE_CODE = { ja: 1, en: 2, fr: 3, it: 4, de: 5, es: 7 };

    check(linkMenuChoice(0xD4) === 'trade' && linkMenuChoice(0xD5) === 'battle' && linkMenuChoice(0xD8) === 'cancel',
        'Gen 1 room selection still distinguishes Trade Center, Colosseum and cancel');

    const menuRace = async ({ vcPick = null, gbPick = null, stop = false }) => {
        const m = {
            linkMenuChoice,
            async enterVcCableClub(_board, { pick, stopped }) {
                await tick();
                if (vcPick !== null) return { selection: vcPick, game: 'vc-game' };
                while (!stopped()) {
                    const followed = pick();
                    if (followed !== null) return { selection: followed, game: 'vc-game' };
                    await tick();
                }
                return null;
            },
            async enterRbyCableClub(_link, { pick, onPick, stopped }) {
                await tick();
                if (gbPick !== null) {
                    onPick?.(gbPick);
                    return gbPick;
                }
                while (!stopped()) {
                    const followed = pick();
                    if (followed !== null) return followed;
                    await tick();
                }
                return null;
            },
        };
        if (stop) m.stopped = true;
        return meetAtLinkMenu(m, {}, {}, { stopped: () => Boolean(m.stopped), onPick: () => {} });
    };
    const vcFirst = await menuRace({ vcPick: 0xD5 });
    check(vcFirst?.choice === 'battle' && vcFirst.game === 'vc-game',
        'the 3DS can choose the Colosseum first and the Game Boy follows');
    const gbFirst = await menuRace({ gbPick: 0xD4 });
    check(gbFirst?.choice === 'trade' && gbFirst.game === 'vc-game',
        'the Game Boy can choose the Trade Center first and the 3DS follows');
    const mixed = await menuRace({ vcPick: 0xD4, gbPick: 0xD5 });
    check(mixed?.mixed?.vc === 'trade' && mixed.mixed.gb === 'battle',
        'a mixed room selection is reported without entering either protocol');
    const cancelledMenu = await menuRace({ vcPick: 0xD8 });
    check(cancelledMenu?.choice === 'cancel', 'a cancel from either room menu stops the other console too');
    const stoppedMenu = await menuRace({ stop: true });
    check(stoppedMenu === null, 'stopping while the room menus wait ends the link promptly');

    {
        let outgoing = 0xD0;
        let received = [0xD0, 0xD0];
        let adopted = false;
        const exchange = async (sent) => {
            const reply = outgoing;
            received.push(sent);
            if (received.length === 3) {
                const pressed = received.slice(1).find((byte) => (byte & 0xF0) === 0xD0 && (byte & 0x0C));
                if (!adopted && pressed !== undefined) adopted = true;
                received = [];
            }
            return reply;
        };
        const game = new VcGame(exchange);
        game.frame = async () => {};
        game.frames = async () => {};
        const followed = await game.followLinkMenu(() => 0xD5);
        check(followed === 0xD5 && adopted,
            'the 3DS menu keeps receiving a Game Boy choice long enough to see it in a kept slot');
    }

    // ---- generated payload and fixed interface

    const redBank0 = P.overlayBanks.find((part) => part.bank === 0);
    const redBank3 = P.overlayBanks.find((part) => part.bank === 3);
    let mappedOffset = 0;
    const continuousBanks = P.overlayBanks.every((part, index) => {
        const ok = part.bank === index && part.offset === mappedOffset
            && part.address >= 0xA000 && part.address + part.length <= 0xC000;
        mappedOffset += part.length;
        return ok;
    });
    check(P.overlayEntryBank === 0 && P.overlayAddress === redBank0.address
        && redBank0.offset === 0
        && continuousBanks && mappedOffset === OVERLAY.length,
    'payload maps each overlay bank contiguously inside the unused SRAM tails');
    check(P.hallOfFameAddress === 0xA598 && P.hallOfFameLength === 0x12C0
        && redBank0.address >= P.hallOfFameAddress + P.hallOfFameLength,
    'overlay bank 0 starts after the untouched Hall of Fame');
    check(P.rngStateBank === 0 && P.rngStateAddress + 5 === P.rngIndexAddress
        && P.rngStateAddress >= redBank0.address
        && P.rngStateAddress + P.rngStateLength <= redBank0.address + redBank0.length
        && P.overlayEntry >= redBank0.address && P.overlayEntry < redBank0.address + redBank0.length,
    'RNG state and overlay entry stay inside SRAM bank 0');
    check(P.runtimeTagAddress === 0xCB10 && P.partyBackupSaveBank === 3
        && P.rngMetadataSaveBank === 3
        && P.rngMetadataSaveAddress + P.rngStateLength <= P.partyBackupSaveAddress
        && P.partyBackupSaveAddress + P.partyBackupLength === 0xC000
        && P.battleBackupMarkerAddress === P.rngMetadataSaveAddress - 2
        && P.battleBackupMarkerAddress + 2 <= P.rngMetadataSaveAddress
        && (!redBank3 || redBank3.address + redBank3.length <= P.rngMetadataSaveAddress),
    'bank 3 keeps overlay code, metadata, party backup and marker in separate regions');
    check(UNIVERSAL.length === 636 && LOADER.length === 256 && GEN1_UNIVERSAL_LOADER.length === 256
        && GEN1_UNIVERSAL_LOADER.every((byte, i) => byte === LOADER[i])
        && SETUP.length === 242 && LAUNCH.length === 493 && EXIT.length === 92 && OVERLAY.length === 6541
        && COLOSSEUM.length === 39,
        'generated payload sizes match the manifest');
    check(P.pleaseWaitText.length === 13 && P.pleaseWaitText.at(-1) === 0x50
        && P.pleaseWaitScreenAddress - P.pleaseWaitTileMapAddress === 204,
    'the cartridge waiting screen carries its localized stock message');
    check(P.colosseumStageAddress === 0xD8BE && P.colosseumTargetAddress === 0xD94E
        && P.colosseumStageOffset === 45 && P.colosseumTargetOffset === 189
        && COLOSSEUM[0] === 0,
    'English Red carries the Colosseum trigger target and stage addresses');
    check(createHash('sha256').update(OVERLAY).digest('hex') === EXPECTED_OVERLAY_SHA256,
        'generated overlay has the verified SHA-256');
    const launchCodeLength = LAUNCH.length - P.wramBundleSize;
    const launchCode = LAUNCH.subarray(0, launchCodeLength);
    let overlayJump = -1;
    for (let at = 0; at + 2 < launchCode.length; at++) {
        if (launchCode[at] === 0xC3
            && (launchCode[at + 1] | (launchCode[at + 2] << 8)) === P.overlayEntry) {
            overlayJump = at;
            break;
        }
    }
    check(launchCodeLength > 0 && P.wramBundleSize > 0 && launchCodeLength + P.wramBundleSize === LAUNCH.length
        && overlayJump >= 0,
    'battle launcher jumps to the generated bank-0 overlay entry before its WRAM bundle');
    const rngIndexBytes = `${(P.rngIndexAddress & 0xFF).toString(16).padStart(2, '0')} ${(P.rngIndexAddress >> 8).toString(16).padStart(2, '0')}`;
    check(hex(launchCode).includes(`ea ${rngIndexBytes}`), 'battle launcher resets the per-battle RNG list index');

    // ---- ACE and ROM identification

    const ace = bridge.buildAcePrefix();
    check(ace.length === 660 && ace.slice(0, 4).every((b) => b === 0) && ace.slice(4, 12).every((b) => b === FD),
        'ACE prefix has the universal payload preamble');
    check(ace.slice(12, 12 + UNIVERSAL.length).every((b, i) => b === UNIVERSAL[i])
        && ace.slice(12 + UNIVERSAL.length, 12 + UNIVERSAL.length + 4).every((b) => b === 0)
        && ace.slice(12 + UNIVERSAL.length + 4, 12 + UNIVERSAL.length + 8).every((b) => b === FD)
        && ace.slice(-4).join() === '1,1,1,0',
    'ACE prefix carries the exact universal payload, checksum request and ROM-specific handoff');

    // ---- Colosseum language profiles and trigger party streams

    for (const [language, profile] of Object.entries(GEN1_COLOSSEUM_PROFILES)) {
        const block = bridge.buildColosseumBlock(profile);
        const partyAt = 18 + 7;
        const patchAt = partyAt + profile.cartridgeLength;
        check(block.length === 226 + profile.cartridgeLength
            && block.subarray(0, 8).every((byte) => byte === FD)
            && block[18] === FD && block.subarray(19, 25).every((byte) => byte === FD)
            && block[patchAt] === FD && block.subarray(patchAt + 1, patchAt + 4).every((byte) => byte === FD)
            && block.subarray(patchAt + 4).length === P.patchLength,
        `${language}: Colosseum block frames random, party and patch sections`);

        const patchedParty = Uint8Array.from(block.subarray(partyAt, patchAt));
        const expectedWire = Uint8Array.from(profile.party);
        const expectedPatches = new Uint8Array(P.patchLength);
        RBYUtils.createPatchesData(expectedWire, expectedPatches, false);
        const expectedParty = bridge.colosseumPartyForCartridge(expectedWire, profile);
        const packedOriginal = bridge.colosseumPartyForCartridge(profile.party, profile);
        const packedStage = profile.stageOffset - (11 - profile.trainerNameLength);
        check(patchedParty.length === profile.cartridgeLength
            && patchedParty.every((byte, index) => byte === expectedParty[index])
            && block.subarray(patchAt + 4).every((byte, index) => byte === expectedPatches[index])
            && block.subarray(partyAt, patchAt).some((byte) => byte === 0xFF),
        `${language}: Colosseum party patches and cartridge packing round-trip`);
        check(packedOriginal.length === profile.cartridgeLength
            && packedOriginal.subarray(packedStage, packedStage + profile.stage.length)
                .every((byte, i) => byte === profile.stage[i])
            && profile.party.length === profile.rawLength
            && profile.party.subarray(profile.stageOffset, profile.stageOffset + profile.stage.length)
                .every((byte, i) => byte === profile.stage[i]),
        `${language}: Colosseum profile carries its generated stage at the normalized offset`);
        if (profile.trigger.length <= profile.monsterNameLength) {
            check(expectedParty.some((_, at) => profile.trigger.every((byte, i) => expectedParty[at + i] === byte)),
                `${language}: packed trigger party contains its complete nickname trigger`);
        }
    }

    for (const variant of Object.values(catalogue)) {
        const profile = GEN1_COLOSSEUM_PROFILES[variant.language];
        const trampoline = Uint8Array.of(0x31, 0xFF, 0xDF, 0x21,
            variant.colosseumStageAddress & 0xFF, variant.colosseumStageAddress >> 8, 0xE9);
        const normalized = profile.party;
        const direct = normalized.subarray(variant.colosseumTargetOffset,
            variant.colosseumTargetOffset + trampoline.length).every((byte, i) => byte === trampoline[i]);
        const shifted = normalized[variant.colosseumTargetOffset] === 0x18
            && normalized[variant.colosseumTargetOffset + 1] === 0x31
            && normalized.subarray(variant.colosseumTargetOffset + 51,
                variant.colosseumTargetOffset + 51 + trampoline.length)
                .every((byte, i) => byte === trampoline[i]);
        check((direct || shifted) && variant.colosseumStageAddress
            === variant.enemyPartyCountAddress + variant.colosseumStageOffset - 11,
        `${variant.id}: Colosseum trigger target reaches its generated stage`);
    }

    for (const [key, variant] of Object.entries(catalogue)) {
        const checksum = Number(key);
        const hi = checksum >> 8;
        const lo = checksum & 0xFF;
        const reply = new Uint8Array(660);
        reply.set([hi, lo, (hi + lo) & 0x7F], reply.length - 3);
        check(bridge.identifyAceRom(reply)?.payload.checksum === variant.checksum,
            `ACE checksum identifies ${variant.name}`);
    }
    const blueReply = new Uint8Array(660);
    blueReply.set([0x9D, 0x0A, 0x27], blueReply.length - 3);
    const wrongSafety = Uint8Array.from(blueReply);
    wrongSafety[wrongSafety.length - 1] ^= 1;
    check(bridge.identifyAceRom(wrongSafety) === null, 'ACE checksum rejects a bad safety byte');
    const unsupported = new Uint8Array(660);
    unsupported.set([0xFF, 0xFF, 0x7E], 657);
    check(bridge.identifyAceRom(unsupported) === null, 'ACE checksum rejects unsupported cartridges');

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

    const westernCart = bridge.wirePartyForCartridge(raw, P);
    check(westernCart.length === P.serialPartyWriteLength && westernCart.every((byte, i) => byte === raw[i]),
        'Western parties copy into the cartridge serial scratch without the three wire padding bytes');
    const westernRoundTrip = bridge.cartridgePartyToWire(
        westernCart.subarray(0, P.trainerNameLength),
        westernCart.subarray(11),
        P.trainerNameLength,
        P.monsterNameLength,
    );
    check(westernRoundTrip.slice(0, 415).every((byte, i) => byte === raw[i]),
        'Western cartridge parties normalize back to the wire layout');

    const japanese = Object.values(catalogue).find((variant) => variant.id === 'yellow_jp_10');
    const jpWire = sampleParty(2, 0x50);
    for (const at of [0, 283, 294, 305, 316, 327, 338, 349, 360, 371, 382, 393, 404]) {
        jpWire.set(Uint8Array.of(0x81, 0x82, 0x83, 0x84, 0x85, 0x50, 0x50, 0x50, 0x50, 0x50, 0x86), at);
    }
    const jpSerial = bridge.wirePartyForCartridge(jpWire, japanese);
    const jpWireAgain = bridge.cartridgePartyToWire(
        jpSerial.subarray(0, 6),
        jpSerial.subarray(11),
        6,
        6,
    );
    check(jpSerial.length === japanese.serialPartyWriteLength && jpSerial.length === 355
        && jpSerial[5] === 0x86 && jpWireAgain[10] === 0x86
        && jpWireAgain.slice(0, 415).every((byte, i) => byte === jpWire[i]),
    'Japanese cartridge parties collapse and expand six-byte names inside their own layout');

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
    fakeLink._write(P.enemyPartyAddress, cartridge);
    const bot = new bridge.Gen1CartBattle({ gbLink: { passiveLink: fakeLink }, seed: RED_SEED });
    const vc = new FakeProtocol(threeDs, bridge.encodeCartridgeParty);
    const gb = new FakeProtocol();
    bot.attach(vc, gb);

    const vcSit = vc.sitToTable();
    await vcSit;
    check(vc.sitCalls.length === 1 && fakeLink.colosseumBlocks.length === 0,
        'the 3DS can sit at the Colosseum table before the cartridge is prepared');
    vc.bufferedResult = false;
    check(await vc.bufferedBattle() === false, 'the 3DS takes its placeholder party before cartridge setup');
    await vc.doBattle(true);
    check(vc.doBattleCalls.at(-1) === true && fakeLink.colosseumBlocks.length === 0
        && bot.vcRound?.vcDone === false,
    'the 3DS can leave its placeholder battle before cartridge setup');
    const gbSit = gb.sitToTable();
    await gbSit;
    check(fakeLink.colosseumBlocks.length === 1 && fakeLink.colosseumBlocks[0].length === 644
        && fakeLink.loaderInstalled,
    'the Colosseum cartridge receives the language trigger blocks and resident loader');
    check(fakeLink.runtimeTags.at(-1)?.join() === bridge.runtimeTag(RED_SEED).join(),
        'setup receives the current room tag before restoring the party');
    check(fakeLink.setupMaps.at(-1)?.join() === '240',
        'setup receives the Colosseum map before launching the battle');
    check(gb.p1Random?.length === 10, 'the Game Boy sends the room RNG list as Player 1');
    check(bot.vcRound?.launched && fakeLink.launches === 1, 'the prepared cartridge launches directly into the first battle');
    check(fakeLink.rngWrites[0]?.join() === initial.join(), 'the first battle gets the initial seed and zero list index');

    vc.bufferedResult = true;
    await vc.sitToTable();
    check(await vc.bufferedBattle(), 'the 3DS completes its real buffered pass');
    await gb.doBattle(false);
    await vc.doBattle(false);
    check(bot.vcRound?.vcDone && bot.vcRound?.gbDone, 'the real buffered pass finishes a round only after both games return');

    const rematchVcSit = vc.sitToTable();
    await tick();
    check(bot.vcRound.number === 1, 'a second sit moves to the next round');
    vc.bufferedResult = false;
    check(await vc.bufferedBattle() === false, 'the rematch starts with the 3DS placeholder pass');
    await vc.doBattle(true);
    const rematchGbSit = gb.sitToTable();
    await rematchVcSit;
    await rematchGbSit;
    const resumedWrite = fakeLink.rngWrites.at(-1);
    check(resumedWrite?.slice(0, 5).join() === '121,88,55,22,5' && resumedWrite?.[5] === 0
        && resumedWrite?.slice(6).join() === seedBytes.join(),
    'a rematch keeps the continued LCG state and resets the RNG list index to zero');
    vc.bufferedResult = true;
    await vc.sitToTable();
    check(await vc.bufferedBattle(), 'the 3DS completes its real rematch transfer');
    await vc.doBattle(false);
    await gb.doBattle(false);
    check(vc.bufferedCalls === 4, 'the 3DS completes its placeholder and real buffered passes for both battles');

    gb.lastRandom = Uint8Array.from(gb.random);
    const randomEcho = await gb.readSection(0, gb.random, true);
    const partyEcho = await gb.readSection(1, threeDs, true);
    const patchEcho = await gb.readSection(2, Uint8Array.from({ length: 197 }, (_, i) => i), true);
    check(randomEcho.join() === gb.random.join()
        && partyEcho.slice(0, 415).every((byte, i) => byte === cartridge[i])
        && partyEcho.slice(415).every((byte) => byte === 0)
        && patchEcho.join() === bot.gbRound.gbcPatches.join(),
    'the Game Boy protocol receives normalized cartridge bytes without a second serial block pass');
    check(gb.fedSections[1].join() === threeDs.join(), 'the Game Boy protocol queues the 3DS party for BFL verification');

    // ---- retained Trade Center entry mode restores the Trade Center map

    {
        const tradeLink = new FakeCartridgeLink({ loader: LOADER, payload: P });
        writeVariantCartridge(tradeLink, P, cartridge);
        const tradeBot = new bridge.Gen1CartBattle({
            gbLink: { passiveLink: tradeLink }, seed: RED_SEED, entry: 'trade',
        });
        const tradeVc = new FakeProtocol(threeDs, bridge.encodeCartridgeParty);
        const tradeGb = new FakeProtocol();
        tradeBot.attach(tradeVc, tradeGb);
        const tradeVcSit = tradeVc.sitToTable();
        const tradeGbSit = tradeGb.sitToTable();
        await tradeVcSit;
        await tradeVc.bufferedBattle();
        await tradeGbSit;
        check(tradeLink.aceSent && tradeBot.vcRound?.launched
            && tradeLink.setupMaps.at(-1)?.join() === '239',
        'the retained Trade Center entry mode returns setup to map $EF');
    }

    // ---- every supported language and revision uses its own addresses and layout

    for (const variant of Object.values(catalogue)) {
        const launchCodeLength = variant.launch.length - variant.wramBundleSize;
        const launchCode = variant.launch.subarray(0, launchCodeLength);
        const launchHex = hex(launchCode);
        const rngIndexBytes = `${(variant.rngIndexAddress & 0xFF).toString(16).padStart(2, '0')} `
            + `${(variant.rngIndexAddress >> 8).toString(16).padStart(2, '0')}`;
        const bank0 = variant.overlayBanks.find((part) => part.bank === 0);
        const bank3 = variant.overlayBanks.find((part) => part.bank === 3);
        let offset = 0;
        const bankMapOk = variant.overlayBanks.every((part, index) => {
            const ok = part.bank === index && part.offset === offset
                && part.address >= 0xA000 && part.address + part.length <= 0xC000;
            offset += part.length;
            return ok;
        });
        check(variant.loader.length === 256 && variant.overlay.length === variant.overlayLength
            && bankMapOk && offset === variant.overlay.length
            && variant.overlayEntryBank === 0
            && bank0 && variant.overlayAddress === bank0.address
            && bank0.address >= variant.hallOfFameAddress + variant.hallOfFameLength
            && variant.rngStateBank === 0
            && variant.rngStateAddress + 5 === variant.rngIndexAddress
            && variant.rngStateAddress >= bank0.address
            && variant.rngStateAddress + variant.rngStateLength <= bank0.address + bank0.length
            && variant.overlayEntry >= bank0.address
            && variant.overlayEntry < bank0.address + bank0.length
            && (!bank3 || bank3.address + bank3.length <= variant.rngMetadataSaveAddress),
        `${variant.id}: payload sizes and runtime addresses match the manifest`);
        let launchJump = -1;
        for (let at = 0; at + 2 < launchCode.length; at++) {
            if (launchCode[at] === 0xC3
                && (launchCode[at + 1] | (launchCode[at + 2] << 8)) === variant.overlayEntry) {
                launchJump = at;
                break;
            }
        }
        check(launchCodeLength > 0 && variant.wramBundleSize > 0
            && launchCodeLength + variant.wramBundleSize === variant.launch.length
            && launchJump >= 0 && launchHex.includes(`ea ${rngIndexBytes}`),
        `${variant.id}: launcher targets its overlay and resets its RNG index`);
        check(variant.serialPartyWriteLength === 11 + variant.partyDataLength
            && variant.partyDataLength === (variant.saveLayout === 'jp' ? 344 : 404),
        `${variant.id}: serialized party uses the target cartridge layout`);

        const variantCartridge = sampleParty(2, 0x31);
        const variantLink = new FakeCartridgeLink({ loader: variant.loader, payload: variant });
        writeVariantCartridge(variantLink, variant, variantCartridge);
        const variantBot = new bridge.Gen1CartBattle({
            gbLink: { passiveLink: variantLink }, seed: RED_SEED, entry: 'colosseum',
        });
        const variantVc = new FakeProtocol(threeDs, bridge.encodeCartridgeParty, LANGUAGE_CODE[variant.language]);
        const variantGb = new FakeProtocol(null, null, LANGUAGE_CODE[variant.language]);
        variantBot.attach(variantVc, variantGb);
        const variantVcSit = variantVc.sitToTable();
        const variantGbSit = variantGb.sitToTable();
        await variantVcSit;
        check(await variantVc.bufferedBattle(), `${variant.id}: 3DS buffered party is accepted`);
        await variantGbSit;
        const overlayPartsWritten = variant.overlayBanks.every((part) => {
            const written = variantLink.overlayWrites.find((item) => (
                item.bank === part.bank && item.address === part.address
                && item.data.length === part.length
            ));
            return written && written.data.every((byte, index) => byte === variant.overlay[part.offset + index]);
        });
        const saveRegionsUntouched = variant.overlayBanks.every((part) => (
            variantLink.sram[part.bank].subarray(0, part.address - 0xA000).every((byte) => byte === 0)
        ));
        const bank3TailUntouched = !bank3 || variantLink.sram[3]
            .subarray(variant.rngMetadataSaveAddress - 0xA000).every((byte) => byte === 0);
        check(variantLink.colosseumBlocks.length === 1
            && variantLink.colosseumBlocks[0].length === 226 + (variant.language === 'ja' ? 353 : 418)
            && variantBot.vcRound?.launched
            && overlayPartsWritten && saveRegionsUntouched && bank3TailUntouched
            && variantLink.execBank === variant.overlayEntryBank
            && variantLink.serialPartyWrites.at(-1)?.join() === bridge.wirePartyForCartridge(threeDs, variant).join()
            && variantLink.exitWrites.at(-1)?.join() === variant.exit.slice(1).join()
            && variantLink.rngWrites.at(-1)?.join() === initial.join(),
        `${variant.id}: Colosseum trigger, launch overlay writes, party transfer and RNG setup all match`);
    }

    // ---- interrupted setup returns to the Trade Center without touching the save

    for (const variant of Object.values(catalogue)) {
        const abortLink = new FakeCartridgeLink({ loader: variant.loader, payload: variant });
        writeVariantCartridge(abortLink, variant, cartridge);
        const abortBot = new bridge.Gen1CartBattle({
            gbLink: { passiveLink: abortLink }, seed: RED_SEED, entry: 'colosseum',
        });
        const abortVc = new FakeProtocol(threeDs, bridge.encodeCartridgeParty);
        const abortGb = new FakeProtocol(null, null, LANGUAGE_CODE[variant.language]);
        abortBot.attach(abortVc, abortGb);
        const abortedSit = abortGb.sitToTable().catch((caught) => caught);
        for (let i = 0; i < 1000 && !abortBot.gbRound; i++) await tick();
        check(Boolean(abortBot.gbRound), `${variant.id}: setup reaches the 3DS-party wait`);
        await abortBot.stop();
        const stopError = await abortedSit;
        check(stopError?.isStop === true && abortBot.closed
            && abortLink.execs.at(-1) === variant.exitRuntimeAddress
            && abortLink.sram.every((bank) => bank.every((byte) => byte === 0)),
        `${variant.id}: stopping before launch ends the sit and executes rollback`);
        const exitImage = abortLink.wram.slice(
            variant.exitRuntimeAddress - 0xC000,
            variant.exitRuntimeAddress - 0xC000 + variant.exit.length - 1,
        );
        check(exitImage.every((byte, i) => byte === variant.exit[i + 1]),
            `${variant.id}: rollback installs the complete exit routine`);
        const rollbackMeta = abortLink.wram.slice(
            variant.runtimeStateScratchAddress - 0xC000,
            variant.runtimeStateScratchAddress - 0xC000 + 10,
        );
        check(rollbackMeta.join() === initial.join(),
            `${variant.id}: rollback hands the exit routine the current room metadata`);
    }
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
