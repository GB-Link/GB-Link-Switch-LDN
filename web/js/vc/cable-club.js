// Gen 1's Cable Club with the 3DS and a Game Boy linked through this page. Red, Blue and Yellow rooms do not say whether they trade
// or battle, so both consoles go through their receptionist and wait at the link menu: the first player to pick decides, and the
// other console takes that pick as it takes a pick from a Game Boy on the other end of a cable.

/**
 * `m`: the trade code (side.js loadTrade). `board`: the 3DS's end (VcConnection). `gbLink`: the GB-Link (GbLinkTradeConnection).
 * `stopped()`: the run is over. `onPick(who, choice)`: a player picked first ('3DS' or 'Game Boy'; 'trade', 'battle' or 'cancel').
 * Resolves with { choice, game } once both consoles have left the menu the same way (game: the 3DS's, for its session in the room),
 * with { mixed: { vc, gb } } when the two picked different ways at the same moment, or with null once stopped.
 */
export async function meetAtLinkMenu(m, board, gbLink, { stopped, onPick = null }) {
    let vcPick = null;
    let gbPick = null;
    let failed = false;
    const over = () => failed || stopped();
    const first = (who, selection) => {
        if (vcPick === null && gbPick === null) onPick?.(who, m.linkMenuChoice(selection));
    };
    const sides = [
        m.enterVcCableClub(board, { stopped: over, pick: () => gbPick }).then((entered) => {
            first('3DS', entered.selection);
            vcPick = entered.selection;
            return entered;
        }),
        m.enterRbyCableClub(gbLink, {
            stopped: over,
            pick: () => vcPick,
            onPick: (selection) => {
                first('Game Boy', selection);
                gbPick = selection;
            },
        }),
    ];
    let entered;
    let gb;
    try {
        [entered, gb] = await Promise.all(sides.map((side) => side.catch((error) => {
            failed = true;
            throw error;
        })));
    } catch (error) {
        if (stopped()) return null;
        throw error;
    }
    if (gb === null || stopped()) return null;
    const vc = m.linkMenuChoice(entered.selection);
    const gbChoice = m.linkMenuChoice(gb);
    if (vc !== gbChoice) return { mixed: { vc, gb: gbChoice } };
    return { choice: vc, game: entered.game };
}
