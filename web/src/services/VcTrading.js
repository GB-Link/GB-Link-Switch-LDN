/**
 * The 3DS as the local game of a trade or battle. The ESP32 board stands in for the 3DS's game as a Game Boy on the other end of a
 * cable, and expects this end to behave as a real game clocking it does (VcGame). The trade and battle code keeps its data, checks
 * and server messages; only the parts that talk to the Game Boy are replaced here, by the game's own routines: the receptionist,
 * the table's syncs, the blocks, and the menus' choices and battle actions, which are nybble syncs.
 *
 * In a sync each game sends its value until it sees the other's. The board shows the 3DS's value before this end sends its own
 * (VcGame.peek), so against another player the 3DS's choices and actions go out first and the other player's go into the 3DS's syncs
 * once they come, in the order a Game Boy's trade and battle go with any other device's, another 3DS included.
 */
import { VcGame } from './VcGame.js?v=108';
import { PokemonNamesForGen } from './TextConversions.js?v=108';
import { sleep } from './Timers.js?v=108';

const CANCEL = 0x0F;
const ACCEPT = 0x02;
const DECLINE = 0x01;

// What each generation's game sends, by phase: the receptionist's sync, the nybble ranges of the Trade Center and the Colosseum,
// and what the pool is told after a trade
const GEN = {
    1: { wait: 0x60, waitNybble: 0, trade: 0x60, battle: 0x60, poolSuccess: 0x61 },
    2: { wait: 0x60, waitNybble: 1, trade: 0x70, battle: 0x80, poolSuccess: 0x91 },
};
const ROOM = { TRADE: 0, BATTLE: 1 };
const ROOM_NAME = ['Trade Center', 'Colosseum'];
// From a closed menu or a battle back to the table no game transfers for at least this long (the screen changes, the walk), and
// the board takes the pause for the end of the menu's exchanges
const WALK_MS = 1000;
// A game back at the table after a battle goes on within this long; one still in the battle waits for its player
const BATTLE_END_LOOK_MS = 1500;

const newGame = (link, stopped) => new VcGame((byte) => link.exchange(byte), {
    stopped,
    look: (high, answer) => link.peek(high, answer),
});

/**
 * Gen 1's Cable Club up to its room when the 3DS's player picks the room, or follows another console's pick (two consoles linked
 * through one page): the receptionist, then the link menu with nothing pressed here until `pick()` gives the other console's
 * selection (VcGame.followLinkMenu). Resolves with the game, which the room's session goes on with (useVcForTrade or useVcForBattle
 * with { game }), and the selection the 3DS went with: D0 | cursor (0 Trade Center, 1 Colosseum, 2 Cancel), 04 for A, 08 for B.
 */
export async function enterVcCableClub(link, { stopped, pick }) {
    const game = newGame(link, stopped);
    await game.role();
    await game.syncNybble(GEN[1].wait, GEN[1].waitNybble);
    const selection = await game.followLinkMenu(pick);
    return { game, selection };
}

/**
 * The parts of a session that reach the 3DS: the room, the table and the blocks. `link`: the board, as VcConnection gives it:
 * exchange(byte) => Promise<reply>, one transfer; peek(high, answer) => Promise<{result, unit}>, a look at the 3DS's next unit.
 * `entered`: the game of enterVcCableClub, when the 3DS is already in the room.
 */
function useVcLink(session, link, gen, room, entered = null) {
    const rules = GEN[gen];
    const stopped = () => session.stopTrade;
    const game = entered ?? newGame(link, stopped);
    game.stopped = stopped;
    const high = room === ROOM.BATTLE ? rules.battle : rules.trade;
    const vc = { game, rules, high, inRoom: false, syncsDone: 0, leftMenu: false };
    session.vcGame = game;
    session.isVc = true;
    // The 3DS's side only works buffered: the other player's page is told so
    session.forcesBuffered = true;
    // The session's waits keep their time behind another tab, as the link's do (Timers.js)
    session.sleep = sleep;

    // Nothing is clocked to keep the 3DS's game going: it waits for this end as for a player
    session.exchangeByte = async function () {
        await sleep(20);
        return this.NO_INPUT;
    };

    session.enterRoom = async function () {
        if (entered) return inRoom(this);
        const name = ROOM_NAME[room];
        // Korea got Gold and Silver only: a Korean game that trades as Gen 1 is one of them in the Time Capsule, which has no menu
        const capsule = gen === 1 && this.language === PokemonNamesForGen.KOREAN_LANGUAGE;
        this.onStatus?.('Host a Cable Club room on the 3DS', 'active', capsule
            ? 'Talk to the Time Capsule receptionist on the 3DS.'
            : `Talk to the Cable Club receptionist on the 3DS and pick the ${name}.`);
        try {
            await game.role();
            this.log('3DS: linked. Waiting at the receptionist…');
            await game.syncNybble(rules.wait, rules.waitNybble);
            let theirs;
            if (gen === 1) {
                // The Cable Club menu, our room chosen
                const selection = await game.followLinkMenu(() => 0xD0 | 0x04 | room);
                theirs = selection & 0x08 ? null : selection & 0x03; // B leaves the menu
            } else {
                theirs = (await game.ensureSync(room + 1)) - 1;
            }
            if (theirs !== room) {
                const other = ROOM_NAME[theirs] ?? 'another room';
                this.log(`[ERROR] The 3DS chose the ${other}. Pick the ${name} on the 3DS.`);
                this.onStatus?.(`The 3DS is in the ${other}`, 'error', `Pick the ${name} on the 3DS.`);
                this.stopTrade = true;
                return false;
            }
            return inRoom(this);
        } catch (error) {
            if (error?.isStop) return false;
            throw error;
        }
    };

    const inRoom = (self) => {
        vc.inRoom = true;
        self.onStatus?.(room === ROOM.BATTLE ? 'Sit at the battle table on the 3DS' : 'Walk to the trade table on the 3DS', 'active');
        return true;
    };

    // The table: Gen 2 syncs 5 then 6 in the room's range, Gen 1 syncs once. From a finished battle to the next, the first is already done.
    const sit = async function () {
        if (!vc.inRoom) return false;
        const skip = vc.syncsDone;
        vc.syncsDone = 0;
        try {
            if (vc.leftMenu && skip < 1) await game.pause(WALK_MS);
            vc.leftMenu = false;
            if (gen === 2) {
                if (skip < 1) await game.syncNybble(high, 5);
                await game.syncNybble(high, 6);
                // The clocking side's two transfers before the blocks (Gen2ToGen2LinkComms)
                await game.frames(3);
                await game.send(0x00);
                await game.send(0x00);
                await game.frames(3);
            } else if (skip < 1) {
                await game.syncNybble(high, 0);
            }
            return true;
        } catch (error) {
            if (error?.isStop) return false;
            throw error;
        }
    };
    session.sitToTable = sit;
    session.sitToTableWithTimeout = sit;

    // A block as the game sends it: its preamble, then the section without the positions a Japanese game leaves out
    session.readSection = async function (index, dataToSend, skipSync = false) {
        if (this.stopTrade) throw new Error('Trade stopped');
        const bufferedRead = this.isBuffered || skipSync || !this.isLinkTrade || index === 0;
        const length = this.getSectionLength(index, bufferedRead);
        const fillers = this.SECTION_FILLERS?.[index] || {};
        this.prepareChecksForSection?.();
        if (index === 2 && this.replacesNames) {
            if (this.bufferedOtherData?.[index]) this.neutralizeNicknamePatches(this.bufferedOtherData[index]);
            if (dataToSend) dataToSend = this.neutralizeNicknamePatches(new Uint8Array(dataToSend));
        }
        const useBuffered = this.isBuffered && this.bufferedOtherData && this.bufferedOtherData[index];
        const source = useBuffered ? this.bufferedOtherData[index] : dataToSend;
        const checker = this.getSectionChecker(index, bufferedRead);
        const sending = this.checkedSectionData(source || [], length, fillers, checker, index);
        this.fedSections[index] = new Uint8Array(sending);

        const device = [];
        for (let i = 0; i < length;) {
            device.push(sending[i] ?? this.NO_DATA);
            i++;
            if (fillers[i]) i += fillers[i][0];
        }
        const starter = this.getSectionStarter(index);
        const preamble = this.SPECIAL_SECTIONS_PREAMBLE_LEN[index] ?? this.SPECIAL_SECTIONS_PREAMBLE_LEN[this.SPECIAL_SECTIONS_PREAMBLE_LEN.length - 1];
        const block = Uint8Array.from([...new Array(preamble).fill(starter), ...device]);
        const progress = (done) => this.onProgress?.(index, Math.min(length, Math.max(0, done - preamble)), length);
        let received;
        try {
            const mail = gen === 2 && room === ROOM.TRADE && index === this.getMailSectionId();
            received = mail ? await game.exchangeAll(block, progress) : await game.exchangeBytes(block, progress);
        } catch (error) {
            if (error?.isStop) throw new Error('Trade stopped');
            throw error;
        }
        const fillersIn = starter === VcGame.PREAMBLE ? [VcGame.PREAMBLE] : [starter, VcGame.NO_DATA];
        const data = VcGame.afterPreamble(received, device.length, fillersIn);
        const out = [];
        for (let at = 0; out.length < length; at++) {
            const fill = fillers[out.length];
            if (fill) for (let j = 0; j < fill[0] && out.length < length; j++) out.push(fill[1]);
            if (out.length < length) out.push(data[at] ?? this.NO_DATA);
        }
        this.onProgress?.(index, length, length);
        return new Uint8Array(out);
    };

    return vc;
}

/**
 * Puts a trade (GSCTrading, RBYTrading) on the 3DS. `link`: the board (useVcLink). `gen`: the generation the game trades as (1 or 2;
 * a Gen 2 game in the Time Capsule trades as Gen 1). `game`: enterVcCableClub's, when the 3DS is already in the Trade Center.
 */
export function useVcForTrade(trading, link, gen, { game: entered = null } = {}) {
    const vc = useVcLink(trading, link, gen, ROOM.TRADE, entered);
    const { game, rules } = vc;
    const base = rules.trade;
    const STOP = base | CANCEL;
    if (trading.isLinkTrade) trading.isBuffered = true;

    // The counter the menu's messages carry: a link trade and Gen 1's pool share one chain for all of them
    const counter = () => {
        if (trading.isLinkTrade || gen === 1) {
            const value = trading.ownCounterId;
            trading.ownCounterId = (value + 1) % 256;
            return value;
        }
        const value = trading.tradeCounter;
        trading.tradeCounter = (value + 1) & 0xFF;
        return value;
    };

    // A pool server's answer, fetched as each generation's trade fetches it
    const serverReply = async (tag) => {
        if (gen === 2) return trading.getServerData(tag);
        delete trading.ws.recvDict[tag];
        trading.ws.sendGetData(tag);
        return trading.waitForMessage(tag, 5000).catch(() => null);
    };

    // The other player's choice: [choice, Pokémon data, valid]
    const peerChoice = async () => {
        if (gen === 2) return trading.getChosenMon();
        const data = await trading.getCounterMessage(trading.MSG_CHC, { timeoutMs: 600000 });
        if (!data || data.length < 2) return null;
        return [data[1], data.slice(2), true];
    };

    const peerAnswer = async (tag) => {
        if (gen === 2 && tag === trading.MSG_ACP) return trading.getAccepted();
        if (gen === 2 && tag === trading.MSG_SUC) return trading.getSuccess();
        const data = await trading.getCounterMessage(tag, { timeoutMs: 120000 });
        return data && data.length >= 2 ? data[1] : null;
    };

    const sendChoice = (choice) => {
        const pokemonData = choice === STOP ? new Uint8Array([choice]) : trading.extractSinglePokemon(choice);
        const chc = new Uint8Array(1 + pokemonData.length);
        chc[0] = counter();
        chc.set(pokemonData, 1);
        trading.ws.sendData(trading.MSG_CHC, chc);
    };

    // As after a Game Boy's cancel: the pool deals a new connection another Pokémon, for the next sit
    const newPoolPokemon = async function () {
        this.bufferedOtherData = null;
        delete this.ws.recvDict[this.MSG_POL];
        const url = this.ws.url;
        this.ws.disconnect();
        await sleep(500);
        await this.ws.connect(url);
    };

    // Pool trade: the pool's Pokémon is ours (first in the party); the 3DS's player picks theirs, or cancels, which the pool answers
    // with its own CANCEL so that both games leave the menu
    const poolMenu = async function () {
        while (!this.stopTrade) {
            this.onStatus?.('Pick a Pokémon on the 3DS');
            const theirs = await game.peek(base);
            if (theirs === VcGame.PREAMBLE) {
                this.log('[ERROR] The 3DS left the trade menu.');
                return;
            }
            if (theirs === STOP) {
                await game.syncNybble(base, CANCEL);
                this.log('The 3DS cancelled the trade. The pool offers another Pokémon at the next sit.');
                this.onStatus?.('Sit at the table again on the 3DS', 'active', 'The pool offers another Pokémon at the next sit.');
                await newPoolPokemon.call(this);
                return;
            }
            this.log(`3DS offered slot ${(theirs & 0x0F) + 1}`);
            sendChoice(theirs);
            await game.syncNybble(base, 0);

            // The pool's verdict on what the 3DS offers comes before the 3DS's own: ours is the pool's
            this.ws.sendData(this.MSG_ACP, new Uint8Array([counter(), base | ACCEPT]));
            const verdict = await serverReply(this.MSG_ACP);
            const poolAccepts = verdict && verdict.length >= 2 && (verdict[1] & 0x0F) === ACCEPT;
            if (!poolAccepts) this.log('The pool declined this Pokémon.');
            this.onStatus?.('Confirm the trade on the 3DS');
            const answer = await game.syncNybble(base, poolAccepts ? ACCEPT : DECLINE);
            if (!(poolAccepts && answer === ACCEPT)) {
                this.log('Trade declined. Back to the selection.');
                this.onStatus?.('Trade declined — pick another Pokémon');
                continue;
            }
            this.onStatus?.('Trading…');
            // The game's check after the trade gets its own value back, as a Game Boy's does
            const success = await game.peek(base);
            await game.syncNybble(base, success & 0x0F);
            this.ws.sendData(this.MSG_SUC, new Uint8Array([counter(), rules.poolSuccess]));
            await serverReply(this.MSG_SUC);
            this.bufferedOtherData = null;
            this.peerPartyData = null;
            this.log('Trade round completed successfully!');
            this.onStatus?.('Trade complete!', 'success');
            break;
        }
    };

    // Link trade, as a Game Boy's goes (GSCTrading.linkTradeMenuLoop): the 3DS's choice goes to the other player, theirs into the
    // 3DS's sync; then the same for the answers
    const linkMenu = async function () {
        if (this.cancelCurrentTrade) {
            // The first pass only swapped the parties: both leave the menu, then sit again for the real trade
            this.cancelCurrentTrade = false;
            this.log('First pass done: the parties are swapped. Cancel on the 3DS, then sit at the table again.');
            this.onStatus?.('Select CANCEL on the 3DS', 'active', 'This first pass only swaps the parties. Then sit at the table again for the real trade.');
            while (!this.stopTrade && (await game.syncNybble(base, CANCEL)) !== CANCEL) { /* back to the selection */ }
            return;
        }
        // A CANCEL always closes the menu, also when the other player picked a Pokémon in the same exchange (the game alone keeps the
        // player who cancelled on CANCEL). The other game gets the cancel and shows its menu again. That player has left, so from
        // then on a pick on the 3DS is answered with CANCEL here and goes nowhere, until CANCEL closes the menu too. Each choice
        // sent still meets one of the other player's.
        const closed = () => this.onStatus?.('Trade menu closed', 'active', 'Sit at the table again on the 3DS to trade.');
        let otherLeft = false;
        while (!this.stopTrade) {
            if (otherLeft) this.onStatus?.('The other player left the trade menu', 'active', 'Select CANCEL on the 3DS, then sit at the table again.');
            else this.onStatus?.('Pick a Pokémon on the 3DS');
            const ours = await game.peek(base);
            if (ours === VcGame.PREAMBLE) {
                this.log('[ERROR] The 3DS left the trade menu.');
                return;
            }
            this.log(`3DS selected 0x${ours.toString(16)}`);
            if (otherLeft) {
                await game.syncNybble(base, CANCEL);
                if (ours === STOP) {
                    this.log('Closing the trade menu.');
                    closed();
                    return;
                }
                this.log('The other player left the trade menu: the 3DS gets CANCEL back.');
                continue;
            }
            sendChoice(ours);

            this.onStatus?.("Waiting for the other player's choice…");
            const peer = await peerChoice();
            if (!peer) {
                this.log("Failed to get the other player's selection");
                return;
            }
            const [theirChoice, theirPokemon, theirValid] = peer;
            this.log(`The other player selected 0x${theirChoice.toString(16)}`);

            if (ours === STOP || theirChoice === STOP) {
                await game.syncNybble(base, CANCEL);
                if (ours === STOP) {
                    this.log(theirChoice === STOP ? 'Both players cancelled - closing the trade menu.'
                        : 'The 3DS cancelled - closing the trade menu (the other player had picked a Pokémon).');
                    closed();
                    return;
                }
                this.log('The other player cancelled and left the trade menu.');
                otherLeft = true;
                continue;
            }
            await game.syncNybble(base, theirChoice & 0x0F);

            this.onStatus?.('Accept or decline the trade on the 3DS');
            let ourAnswer = await game.peek(base);
            if (!theirValid) ourAnswer = base | DECLINE;
            this.ws.sendData(this.MSG_ACP, new Uint8Array([counter(), ourAnswer]));
            this.onStatus?.('Waiting for the other player to confirm…');
            let theirAnswer = await peerAnswer(this.MSG_ACP);
            if (theirAnswer === null) {
                this.log("Failed to get the other player's answer");
                return;
            }
            if (!theirValid) theirAnswer = base | DECLINE;
            await game.syncNybble(base, theirAnswer & 0x0F);
            const accepted = (ourAnswer & 0x0F) === ACCEPT && (theirAnswer & 0x0F) === ACCEPT;
            if (!accepted) {
                this.log('Trade declined.');
                this.onStatus?.('Trade declined — pick another Pokémon');
                continue;
            }

            this.log('Trade accepted by both parties!');
            this.onStatus?.('Trading…');
            if (gen === 2) await this.exchangeNeedData(ours, theirChoice, theirPokemon);
            else await this.exchangeNeedData(ours, theirChoice);
            // The game's check after the trade gets its own value back, as a Game Boy's does
            const success = await game.peek(base);
            this.ws.sendData(this.MSG_SUC, new Uint8Array([counter(), success]));
            await game.syncNybble(base, success & 0x0F);
            await peerAnswer(this.MSG_SUC);
            this.completedTradeCount++;
            this.gbPartyData = null;
            this.log('Trade completed successfully!');
            this.onStatus?.('Trade complete!', 'success');
            return;
        }
    };

    const run = (menu) => async function () {
        this.onExchangeDone?.();
        try {
            await menu.call(this);
        } catch (error) {
            if (!error?.isStop) throw error;
        } finally {
            vc.leftMenu = true;
        }
    };
    trading.tradeMenuLoop = run(function () { return this.isLinkTrade ? linkMenu.call(this) : poolMenu.call(this); });
    trading.linkTradeMenuLoop = run(linkMenu);
    return trading;
}

/**
 * Puts a battle (GSCBattling, RBYBattling) on the 3DS. `link`: the board (useVcLink). Its game is Player 2, as it is to any game that
 * clocks it; the other player's game plays Player 1 when it can. `game`: enterVcCableClub's, when the 3DS is already in the Colosseum.
 */
export function useVcForBattle(battling, link, gen, { game: entered = null } = {}) {
    const vc = useVcLink(battling, link, gen, ROOM.BATTLE, entered);
    const { game, high } = vc;
    battling.canDropCommands = false;
    battling.isBuffered = true;
    battling.endBattle = async () => {};

    // Both games' last values could have been the table's first sync (GSCBattling.hasBattleEnded): a game back at the table goes on at
    // once, Gen 2 to the table's second sync, Gen 1 to the blocks, where a battle's next turn waits for its player
    const battleOver = async () => {
        const next = await game.look(high, BATTLE_END_LOOK_MS);
        return gen === 2 ? next === (high | 6) : next === VcGame.PREAMBLE;
    };

    battling.doBattle = async function (close = false) {
        this.onExchangeDone?.();
        this.initialSitPosition = 0;
        this.currOwnMonIndex = 0;
        this.currOtherMonIndex = 0;
        try {
            if (close) {
                // The placeholder party is not the other player's: the 3DS runs from it, and the next battle uses their data
                this.log('Battling the placeholder party: the 3DS leaves it after one action.');
                this.onStatus?.('Pick any action on the 3DS', 'active', 'This first battle only swaps the parties. Then start a battle again.');
                await game.syncNybble(high, this.STOP_BATTLE & 0x0F);
                this.resetTrade();
                this.exitOrNew = true;
                this.log('Battle closed.');
                return;
            }
            while (!this.stopTrade) {
                this.onStatus?.('Choose an action on the 3DS', 'active');
                const sent = await game.peek(high);
                if (sent === VcGame.PREAMBLE) {
                    // Back at the table already: the last sync was its first
                    vc.syncsDone = 1;
                    this.exitOrNew = true;
                    this.log('Battle over. The 3DS is back at the table.');
                    break;
                }
                this.sendChosenOption(sent);
                this.onStatus?.("Waiting for the other player's action…", 'active');
                const data = await this.getChosenOption();
                if (!data) {
                    if (!this.stopTrade) this.log("[ERROR] The other player's action never arrived - leaving the battle.");
                    break;
                }
                const [received, valid] = data;
                if (!valid) this.log('[WARN] Issue detected with the command sent by the other player!');
                await game.syncNybble(high, received & 0x0F);
                this.log(`3DS action: 0x${sent.toString(16)}; the other player's: 0x${received.toString(16)}`);
                if (this.isChoiceStop(sent) || this.isChoiceStop(received)) {
                    this.exitOrNew = true;
                    this.log('Battle closed.');
                    break;
                }
                this.updateBattleInformation(sent, received);
                if (this.couldBattleHaveEnded(sent, received) && await battleOver()) {
                    vc.syncsDone = 1;
                    this.exitOrNew = true;
                    this.log('Battle over. Both games are back at the table.');
                    break;
                }
            }
        } catch (error) {
            if (!error?.isStop) throw error;
        } finally {
            vc.leftMenu = true;
        }
    };
    return battling;
}
