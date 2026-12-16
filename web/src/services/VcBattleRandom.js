/**
 * A Gen 1 link battle's random numbers as a 3DS makes them. Cartridges take them from the ten numbers the two games exchange
 * before the battle. The 3DS's Virtual Console instead hooks the end of the game's BattleRandom and hands it the next number of a
 * generator of its own, which the room's host seeds once for the wireless session and stamps on the units it sends. A game linked
 * with a 3DS has to draw from the same generator, call for call, or the two battles part at the first move that can miss. Gen 2
 * is not hooked on the 3DS and keeps its exchanged numbers.
 */
import { identifyRom } from '../emulator/RomInfo.js?v=108';

// The end of BattleRandom in every Gen 1 version and language: cp 9 / ld a,[hl] / pop bc / pop hl / ret c. The 3DS hooks the ret c
const BATTLE_RANDOM_END = [0xFE, 0x09, 0x7E, 0xC1, 0xE1, 0xD8];
const MULTIPLIER = 0x5D588B656C078965n;
const INCREMENT = 0x269EC3n;
const MASK = (1n << 64n) - 1n;

/** Where the 3DS hooks this game's BattleRandom, as an offset in the ROM; -1 for a game the 3DS does not hook. */
export function battleRandomHook(rom) {
    if (identifyRom(rom)?.gen !== 1) return -1;
    let found = -1;
    const last = BATTLE_RANDOM_END.length - 1;
    for (let at = rom.indexOf(BATTLE_RANDOM_END[0]); at >= 0; at = rom.indexOf(BATTLE_RANDOM_END[0], at + 1)) {
        if (!BATTLE_RANDOM_END.every((byte, i) => rom[at + i] === byte)) continue;
        if (found >= 0) return -1;
        found = at + last;
    }
    return found;
}

export class VcBattleRandom {
    /** `seed`: the 32 bits the room's host seeded the session with (the board's 'state' event). */
    constructor(seed) {
        this.state = BigInt(seed >>> 0);
    }

    /** The next number, as the 3DS puts it in register A. */
    next() {
        this.state = (this.state * MULTIPLIER + INCREMENT) & MASK;
        return Number((this.state >> 32n) & 0xFFn);
    }
}
