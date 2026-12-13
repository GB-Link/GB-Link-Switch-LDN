/**
 * Gen 1's Cable Club up to its room for a Game Boy on a GB-Link, when its player picks the room or follows another console's pick
 * (two consoles linked through one page; the 3DS's side is VcTrading.js's enterVcCableClub). With the adapter's passive mode the
 * Game Boy drives the clock from the receptionist on, so it plays Player 1 in a battle and its own pick always stands. The trade or
 * battle then goes on in the room with { inRoom: true }.
 *
 * The link menu's byte: D0 | cursor (0 Trade Center, 1 Colosseum, 2 Cancel), 04 with A pressed, 08 with B. A game whose player has
 * not pressed takes the other game's pressed byte as its own; when both pressed, the game that drives the clock keeps its own.
 */

import { sleep } from './Timers.js?v=108';

const NO_INPUT = 0xFE;
const NO_DATA = 0x00;
// The receptionist's sync ("Please wait"), and the link menu's bytes with nothing pressed
const SYNC = new Set([0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x6F]);
const MENU = new Set([0xD0, 0xD1, 0xD2, 0xD3, 0xD4]);
const NOTHING_PRESSED = 0xD0;
const PRESSED = 0x0C;
// A game in the menu sends its selection every frame or two: one that has sent none for this long has left the menu
const LEFT_MENU_MS = 300;

/** What a link menu selection picks: 'trade', 'battle' or 'cancel'. */
export function linkMenuChoice(selection) {
    if (selection & 0x08) return 'cancel';
    return ['trade', 'battle', 'cancel', 'cancel'][selection & 0x03];
}

/**
 * Takes the Game Boy through the receptionist and the link menu. `usb`: the GB-Link connection (writeByte, readByte, passiveLink).
 * `pick()`: the other console's selection once it has one, else null. `onPick(selection)`: the Game Boy's player pressed first.
 * Resolves with the selection the Game Boy went with, or null once `stopped()`.
 */
export async function enterRbyCableClub(usb, { stopped = () => false, pick = () => null, onPick = null } = {}) {
    const passive = usb.passiveLink;
    if (passive) {
        await passive.setMaster(true);
        await passive.setIdleByte(NO_INPUT);
        if (!await passive.connect(0x02, stopped)) return null;
    }
    let decided = false;
    let menuAt = 0;
    const left = () => decided && performance.now() - menuAt > LEFT_MENU_MS;
    const exchange = passive
        ? (byte) => passive.exchange(byte, () => stopped() || left())
        : async (byte) => {
            await usb.writeByte(byte);
            try {
                return await usb.readByte();
            } catch (error) {
                if (error?.isTimeout) return NO_DATA;
                throw error;
            }
        };

    // The receptionist: the connection, in which the side that answers 02 drives the clock, then its sync, until the menu
    for (const [byte, until] of [[passive ? 0x02 : 0x01, SYNC], [0x60, MENU]]) {
        for (;;) {
            if (stopped()) return null;
            if (until.has(await exchange(byte))) break;
            if (!passive) await sleep(1);
        }
    }

    // The link menu: nothing pressed here until the other console's pick comes, which then goes out until the Game Boy has left
    menuAt = performance.now();
    let sent = NOTHING_PRESSED;
    let own = null;
    while (!stopped()) {
        if (own === null && !(sent & PRESSED)) sent = pick() ?? NOTHING_PRESSED;
        const reply = await exchange(sent);
        if (reply === null) break;
        if ((reply & 0xF0) === 0xD0) {
            menuAt = performance.now();
            // A press of its player's stands when the Game Boy drives the clock, or when nothing pressed went out to it
            if ((reply & PRESSED) && own === null && (passive || !(sent & PRESSED))) {
                own = reply;
                onPick?.(own);
            }
        }
        decided = own !== null || !!(sent & PRESSED);
        if (left()) break;
        if (!passive) await sleep(1);
    }
    if (stopped()) return null;
    // The byte still queued would go out with the Game Boy's first transfer at the table, its answer to nobody
    if (passive) await passive.restart();
    return own ?? sent;
}
