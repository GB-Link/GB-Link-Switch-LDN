// The page's 3DS side: a game played in this page linked with the 3DS, the 3DS trading with the pool, the 3DS online, and the
// 3DS with a Game Boy on the GB-Link through this computer. The board stands in for the 3DS's end of a link cable (its 3DS mode,
// src/services/VcBoard.js), and the Pokémon page's trade, battle and emulator code (copied under src/,
// tools/sync-pokemon-web.sh) does the rest, with that page's servers or, for the Game Boy, a room in this page (room.js).

import { SettingsManager } from '../../src/services/SettingsManager.js?v=108';
import { ROOM } from '../../src/services/VcWire.js?v=108';
import { GbLinkTradeConnection } from './gblink-connection.js';
import { joinRoom } from './room.js';

const GEN_STORE = 'gblink-3ds-gen';
const GAMES = { 1: 'Red, Blue or Yellow', 2: 'Gold, Silver or Crystal' };
const KOREAN_CAPSULE = 'Korean Gold or Silver in the Time Capsule';
const ROOMS = { link: 'Trade Center', trade: 'Trade Center', battle: 'Colosseum' };

// A Gen 2 room is its game's Trade Center or Colosseum: each language's Gold, Silver and Crystal (three titles from 0x1723 on) host
// the one under its Gold's id and the other under its Silver's. A Gen 1 room does not say.
function roomKind(commId) {
    const offset = (((commId >>> 8) & 0xFFFF) - 0x1723) % 3;
    return offset === 0 ? 'link' : offset === 1 ? 'battle' : null;
}
const KIND_STORE = 'gblink-3ds-kind';
const ROOM_STORE = 'gblink-3ds-room';
const GB_LANGUAGE_STORE = 'gblink-3ds-gb-language';
// The games' languages, as the trade code numbers them
const LANGUAGES = [1, 2, 3, 4, 5, 6, 7];
const JAPANESE = 1;
const KOREAN = 6;
const ENGLISH = 2;
const LANGUAGE_NAMES = { 1: 'Japanese', 2: 'English', 3: 'French', 4: 'Italian', 5: 'German', 6: 'Korean', 7: 'Spanish' };
// The Western languages in the order of their titles: English, German, French, Spanish, Italian
const WESTERN = [ENGLISH, 5, 3, 7, 4];

// The language of the game whose room it is, from the title in its comm id (0x0017xxyy, xx the title; PokeUDS games/vc.py): Japan's
// four Gen 1 titles, then three for each Western language, and in Gen 2 Japan's three, three for each Western language and Korea's
// Gold and Silver. Null for a title not among them. English and Japanese Red have been seen on the air; the others follow the
// 3DS's title list.
function roomLanguage(commId) {
    const title = (commId >>> 8) & 0xFFFF;
    if (title >= 0x170C && title <= 0x170F) return JAPANESE;
    if (title >= 0x1710 && title <= 0x171E) return WESTERN[Math.floor((title - 0x1710) / 3)];
    if (title >= 0x1723 && title <= 0x1725) return JAPANESE;
    if (title >= 0x1726 && title <= 0x1734) return WESTERN[Math.floor((title - 0x1726) / 3)];
    if (title === 0x1735 || title === 0x1736) return KOREAN;
    return null;
}
// The trade code's kinds of status, as this page's tones.
const TONES = { success: 'good', error: 'bad', warning: 'warn', active: '' };

export const loadTrade = () => Promise.all([
    import('../../src/services/WebSocketClient.js?v=108'),
    import('../../src/services/TradingProtocol.js?v=108'),
    import('../../src/services/RBYTrading.js?v=108'),
    import('../../src/services/GSCTrading.js?v=108'),
    import('../../src/services/GSCTradingKOR.js?v=108'),
    import('../../src/services/RBYBattling.js?v=108'),
    import('../../src/services/GSCBattling.js?v=108'),
    import('../../src/services/VcConnection.js?v=108'),
    import('../../src/services/VcTrading.js?v=108'),
    import('../../src/services/RBYCableClub.js?v=108'),
    import('./cable-club.js'),
]).then(([ws, protocol, rbyTrade, gscTrade, gscTradeKor, rbyBattle, gscBattle, connection, vcTrading, rbyCableClub, cableClub]) => ({
    WebSocketClient: ws.WebSocketClient,
    TradingProtocol: protocol.TradingProtocol,
    RBYTrading: rbyTrade.RBYTrading,
    GSCTrading: gscTrade.GSCTrading,
    GSCTradingKOR: gscTradeKor.GSCTradingKOR,
    RBYBattling: rbyBattle.RBYBattling,
    GSCBattling: gscBattle.GSCBattling,
    VcConnection: connection.VcConnection,
    useVcForTrade: vcTrading.useVcForTrade,
    useVcForBattle: vcTrading.useVcForBattle,
    enterVcCableClub: vcTrading.enterVcCableClub,
    enterRbyCableClub: rbyCableClub.enterRbyCableClub,
    linkMenuChoice: rbyCableClub.linkMenuChoice,
    meetAtLinkMenu: cableClub.meetAtLinkMenu,
}));

let emulatorModules = null;
const loadEmulator = async () => (emulatorModules ??= await Promise.all([
    import('../../src/emulator/GameBoyEmulator.js?v=108'),
    import('../../src/emulator/EmulatorInput.js?v=108'),
    import('../../src/emulator/GameStore.js?v=108'),
    import('../../src/emulator/GameClock.js?v=108'),
    import('../../src/emulator/RomInfo.js?v=108'),
    import('../../src/services/VcEmulatorLink.js?v=108'),
]).then(([core, input, store, clock, info, link]) => ({
    GameBoyEmulator: core.GameBoyEmulator,
    EmulatorInput: input.EmulatorInput,
    GameStore: store.GameStore,
    gameId: store.gameId,
    withLocalClock: clock.withLocalClock,
    identifyRom: info.identifyRom,
    gameTitle: info.gameTitle,
    VcEmulatorLink: link.VcEmulatorLink,
})));

const ROM_FILE = /\.(gb|gbc|sgb)$/i;
const SAVE_FILE = /\.(sav|srm)$/i;
const MAX_SAVE = 0x20000 + 0x100;

const svgIcon = (body) => `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">${body}</svg>`;
const SPEAKER = '<path d="M4 9h4l5-4v14l-5-4H4z"/>';
const ICONS = {
    soundOn: svgIcon(`${SPEAKER}<path d="M16.5 9a4 4 0 0 1 0 6M19 6.5a7.5 7.5 0 0 1 0 11"/>`),
    soundOff: svgIcon(`${SPEAKER}<path d="M17 9.5l5 5M22 9.5l-5 5"/>`),
    enterFull: svgIcon('<path d="M4 9V4h5M15 4h5v5M20 15v5h-5M9 20H4v-5"/>'),
    exitFull: svgIcon('<path d="M9 4v5H4M20 9h-5V4M15 20v-5h5M4 15h5v5"/>'),
};

/**
 * host: { $, log(source, text), setLine(id, text, tone), twice(button, warning, action), describe(error), remember(key, value),
 * remembered(key), render() (the whole page), path() (the shown one), board() (resolves with the board in its 3DS mode, VcBoard),
 * boardBlocker(what) (why the board cannot link with the 3DS now for `what`, or null), adapter() (the GB-Link: { link, passive }, or null),
 * adapterBlocker() (why the GB-Link cannot carry a Game Boy's link now, or null), done() (a Game Boy's run through this computer
 * is over) }.
 */
export function createVcSide(host) {
    const { $ } = host;
    const settings = new SettingsManager();
    const s = {
        gen: host.remembered(GEN_STORE) === '1' ? 1 : 2,
        kind: host.remembered(KIND_STORE) === 'battle' ? 'battle' : 'link',
        starting: null,     // pool | online | computer | emu, while the board is readied for it
        // the 3DS with the pool, online or with the Game Boy (computer): { what, kind, players, sockets, connection, gbLink, done,
        // headline, hint, tone (the 3DS's), gb: { headline, hint, tone } (the Game Boy's), progress, turn }
        run: null,
        notes: {},          // pool | online | computer | emu -> { text, tone }: how the last one ended, or why it did not start
        watched: null,      // the board whose reports of its link are followed
        boardState: null,   // its last: { room, session, phase, gen, channel }
        emu: null,          // { emulator, input, modules }
        game: null,         // the game it plays: { id, name, rom, info, saveSize }
        kept: [],           // the games kept in this browser
        unsaved: false,     // the game saved since its save file was last downloaded
        emuStarting: false,
        emuNote: null,
        muted: false,
        full: false,
        link: null,         // VcEmulatorLink while the game is linked with the 3DS
    };

    const language = () => {
        const chosen = Number(settings.get('language'));
        return LANGUAGES.includes(chosen) ? chosen : 2;
    };
    // Korea got Gold and Silver only: Korean with Gen 1 picked is one of them in the Time Capsule, which only trades
    const koreanCapsule = () => s.gen === 1 && language() === KOREAN;
    const onlineKind = () => (koreanCapsule() ? 'link' : s.kind);
    // The Game Boy's game, through this computer: the 3DS's language (`of3ds`) unless another was picked
    const gbLanguage = (of3ds = language()) => {
        const chosen = Number(host.remembered(GB_LANGUAGE_STORE));
        return LANGUAGES.includes(chosen) ? chosen : of3ds;
    };
    // The 3DS's game's language: its room's (roomLanguage), else the one picked. A picked one the room contradicts becomes the
    // room's, so that the picker shows what the 3DS plays. A Korean pick stands in Gen 1: Korea got Gold and Silver only, so it is one
    // of them in the Time Capsule, whose room is not a Korean Gen 1 title's.
    function gameLanguage(room, log) {
        const picked = language();
        const ofRoom = room?.commId ? roomLanguage(room.commId) : null;
        if (!ofRoom || (room.gen === 1 && picked === KOREAN)) return picked;
        if (ofRoom !== picked) {
            log(`the 3DS's room is a ${LANGUAGE_NAMES[ofRoom]} game's, not ${LANGUAGE_NAMES[picked]} as picked: it plays as ${LANGUAGE_NAMES[ofRoom]}`);
            settings.set('language', ofRoom);
            render();
        }
        return ofRoom;
    }
    const verbose = () => Boolean(settings.get('verbose'));
    const busy = () => Boolean(s.run || s.link || s.starting);

    // ------------------------------------------------------------ the board's reports

    function watch(board) {
        if (s.watched === board) return;
        unwatch();
        s.watched = board;
        s.boardState = null;
        board.addEventListener('state', onBoardState);
    }

    function unwatch() {
        s.watched?.removeEventListener('state', onBoardState);
        s.watched = null;
        s.boardState = null;
    }

    function onBoardState(event) {
        s.boardState = event.detail;
        renderEmuLink();
    }

    async function readyBoard(what) {
        s.starting = what;
        s.notes[what] = { text: 'Putting the board in its 3DS mode…', tone: '' };
        host.render();
        try {
            const board = await host.board();
            s.notes[what] = null;
            return board;
        } catch (error) {
            s.notes[what] = { text: host.describe(error), tone: 'bad' };
            s.starting = null;
            host.render();
            return null;
        }
    }

    function startError(error) {
        if (error?.code === 'no-key') return 'The board needs the 3DS key from step 1.';
        return `The link to the 3DS did not start: ${host.describe(error)}`;
    }

    // ------------------------------------------------------------ the 3DS with the pool, online, or with a Game Boy through this computer

    function runBlocker(what) {
        if (s.run || s.link || s.starting) return null;
        if (what === 'online' && !roomCode()) return 'Enter a room code of up to five digits, or press New code.';
        if (what === 'computer') return host.boardBlocker(what) ?? host.adapterBlocker();
        return host.boardBlocker(what);
    }

    function roomCode() {
        const code = $('vc-room').value.trim();
        return /^\d{1,5}$/.test(code) ? code.padStart(5, '0') : null;
    }

    // The trade code for one player: the 3DS through the board (vc, `link` a VcConnection), or a Game Boy through the GB-Link
    // `game`: the 3DS's game once it is in the room (VcTrading.js); `inRoom`: the Game Boy is too
    function playerCode(m, link, ws, { gen, kind, lang, vc, log, game = null, inRoom = false }) {
        const battle = kind === 'battle';
        const options = {
            language: lang,
            profanityFilter: settings.get('profanityFilter'),
            defaultPokemonNames: settings.get(battle ? 'battleDefaultPokemonNames' : 'tradeDefaultPokemonNames'),
            defaultTrainerNames: settings.get(battle ? 'battleDefaultTrainerNames' : 'tradeDefaultTrainerNames'),
            clientType: m.TradingProtocol.CLIENT_TYPE_JS_USB,
            verbose: verbose(),
            crashOnSyncDrop: settings.get('crashOnSyncDrop'),
            inRoom,
        };
        // The 3DS plays buffered only, which it forces on the other player: a mode it asks for is never taken
        if (vc) options.negotiationPrompt = async () => false;
        // A Game Boy with the 3DS plays buffered from the start
        const buffered = vc ? settings.get(battle ? 'isBufferedBattle' : 'isBuffered') : true;
        const sanity = settings.get('doSanityChecks');
        if (battle) {
            const Battle = gen === 1 ? m.RBYBattling : m.GSCBattling;
            const protocol = new Battle(link, ws, log, kind, buffered, sanity, { ...options, battleTurnTime: settings.get('battleTurnTime') });
            if (vc) m.useVcForBattle(protocol, link, gen, { game });
            return protocol;
        }
        const Trade = gen === 1 ? m.RBYTrading : lang === KOREAN ? m.GSCTradingKOR : m.GSCTrading;
        const more = gen === 2 ? { convertToEggs: settings.get('convertToEggs') } : {};
        const protocol = new Trade(link, ws, log, kind, buffered, sanity, { ...options, maxLevel: settings.get('maxLevel'), ...more });
        if (vc) m.useVcForTrade(protocol, link, gen, { game });
        return protocol;
    }

    // A player's reports into the run: `view` takes its status, `who` names it in the progress when there are two
    function follow(run, protocol, view, who = '') {
        protocol.onStatus = (text, type = 'active', detail = '') => {
            view.headline = text;
            view.hint = detail;
            view.tone = TONES[type] ?? '';
            renderRun(run.what);
        };
        protocol.onProgress = (section, done, total) => {
            const label = protocol.SECTION_NAMES?.[section] ?? `Section ${section}`;
            run.progress = { label: who ? `${who}, ${label}` : label, done, total };
            renderRun(run.what);
        };
        protocol.onExchangeDone = () => { run.progress = null; renderRun(run.what); };
        if (run.kind === 'battle') {
            protocol.onTurnWait = (seconds) => startTurnWait(run, seconds);
            protocol.onTurnWaitEnd = () => endTurnWait(run);
        }
    }

    async function startRun(what) {
        if (busy() || runBlocker(what)) return;
        const gen = s.gen;
        const kind = what === 'pool' ? 'pool' : onlineKind();
        const room = what === 'online' ? roomCode() : null;
        if (room) host.remember(ROOM_STORE, room);
        const board = await readyBoard(what);
        if (!board) return;
        const m = await loadTrade();

        let url = String(settings.get('serverUrl') || SettingsManager.DEFAULTS.serverUrl).replace(/\/+$/, '');
        url += kind === 'pool' ? `/pool${gen}` : kind === 'battle' ? `/bttl${gen}/${room}` : `/link${gen}/${room}`;
        const ws = new m.WebSocketClient();
        const connection = new m.VcConnection(board);
        const log = (text) => host.log('3ds', text);
        const run = { what, kind, players: [], sockets: [ws], connection, headline: 'Host a Cable Club room on the 3DS', hint: '', tone: '', progress: null, turn: null, wake: null };
        s.run = run;
        s.starting = null;
        const game = koreanCapsule() ? KOREAN_CAPSULE : GAMES[gen];
        log(kind === 'pool' ? `the 3DS's ${game} trades with the pool` : `the 3DS's ${game} ${kind === 'battle' ? 'battles' : 'trades'} in room ${room}`);
        host.render();
        // The 3DS's room first, which tells its game's language; the server once it is joined, as the server closes a connection
        // that stays quiet while the player sets up the 3DS
        run.done = (async () => {
            const joined = joinedRoom(board, run);
            try {
                await connection.start(gen, { log: verbose() });
                const room3ds = await joined;
                if (!room3ds) return;
                const lang = gameLanguage(room3ds, log);
                Object.assign(run, { headline: 'Connecting to the server…', hint: '' });
                renderRun(what);
                try {
                    await ws.connect(url);
                } catch (error) {
                    log(`the server at ${url} did not answer${error instanceof Error ? `: ${host.describe(error)}` : ''}`);
                    Object.assign(run, { headline: 'The trade server did not answer. Try again in a moment.', tone: 'bad' });
                    return;
                }
                if (run.stopped) return;
                ws.debug = verbose();
                const protocol = playerCode(m, connection, ws, { gen, kind, lang, vc: true, log });
                if (kind !== 'pool') protocol.room = room;
                run.players = [protocol];
                follow(run, protocol, run);
                ws.onDisconnect = () => {
                    if (protocol.stopTrade) return;
                    log('the server closed the connection');
                    run.headline = 'The server connection was lost';
                    run.hint = 'Press Start to connect again.';
                    run.tone = 'bad';
                    protocol.stopTrade = true;
                };
                await protocol.startTrade();
            } catch (error) {
                log(`stopped: ${host.describe(error)}`);
                run.headline = startError(error);
                run.hint = '';
                run.tone = 'bad';
            } finally {
                run.wake?.();
                endTurnWait(run);
                await connection.stop();
                ws.onDisconnect = null;
                for (const player of run.players) player.stopVEC2Flood?.();
                if (ws.isConnected) ws.disconnect();
                if (s.run === run) {
                    s.run = null;
                    s.notes[what] = run.stopped ? { text: 'Stopped.', tone: '' } : { text: run.headline, tone: run.tone === 'good' ? '' : run.tone };
                    host.render();
                }
            }
        })();
    }

    // The 3DS and the Game Boy on the GB-Link as two players in a room in this page, each with the trade code the Pokémon page
    // gives its player. The board joins the 3DS's room first: the room's game tells the generation both play, and in Gen 2 the
    // room is the Trade Center or the Colosseum. In Gen 1 both games wait at the Cable Club room menu and either player may
    // choose; Trade Center takes the existing trade path, while Colosseum launches the stock-cartridge battle payload there.
    async function startComputer() {
        if (busy() || runBlocker('computer')) return;
        const board = await readyBoard('computer');
        if (!board) return;
        const m = await loadTrade();
        const adapter = host.adapter();
        if (!adapter) {
            s.notes.computer = { text: host.adapterBlocker() ?? 'Connect the GB-Link adapter in step 2.', tone: 'bad' };
            s.starting = null;
            host.done();
            host.render();
            return;
        }

        const connection = new m.VcConnection(board);
        const log = (text) => host.log('3ds', text);
        const gbLog = (text) => host.log('gb', text);
        const run = {
            what: 'computer', kind: null, gen: 0, players: [], sockets: [], connection, gbLink: null,
            headline: 'Host a Cable Club room on the 3DS', hint: 'Talk to the receptionist and pick the Trade Center or the Colosseum.', tone: '',
            gb: { headline: 'Wait for the 3DS’s room', hint: '', tone: '' },
            progress: null, turn: null, wake: null,
        };
        s.run = run;
        s.starting = null;
        host.render();
        run.done = (async () => {
            const joined = joinedRoom(board, run);
            try {
                await connection.start(0, { log: verbose() });
                const room = await joined;
                if (!room) return;
                const { gen } = room;
                const gbLink = new GbLinkTradeConnection(adapter.link, adapter.passive);
                Object.assign(run, { gen, gbLink });
                await gbLink.start();
                let kind;
                let game = null;
                let seed = null;
                let session = room.session ?? null;
                if (gen === 2) {
                    kind = roomKind(room.commId ?? 0);
                    if (!kind) throw new Error(`the 3DS's room (${(room.commId ?? 0).toString(16).padStart(8, '0')}) is not a Trade Center or a Colosseum this page knows`);
                    log(`the 3DS's room is a Gen 2 game's ${ROOMS[kind]}`);
                } else {
                    // Gen 1 rooms do not say whether they trade or battle. Both games wait at the room menu;
                    // the first player to choose is followed by the other, and the chosen room decides the path.
                    Object.assign(run, {
                        headline: 'Pick the Cable Club room on either console',
                        hint: 'Both games wait at the room menu. Either player can choose Trade Center or Colosseum first.',
                    });
                    Object.assign(run.gb, {
                        headline: 'Talk to the Cable Club receptionist on the Game Boy',
                        hint: 'Stay on the room menu, or pick first: the 3DS will follow your choice.',
                    });
                    host.render();
                    const met = await m.meetAtLinkMenu(m, connection, gbLink, {
                        stopped: () => Boolean(run.stopped),
                        onPick: (who, choice) => log(`${who} picked ${choice === 'battle' ? 'the Colosseum' : choice === 'trade' ? 'the Trade Center' : 'Cancel'}`),
                    });
                    if (!met || run.stopped) return;
                    if (met.mixed) {
                        const roomName = { link: 'Trade Center', trade: 'Trade Center', battle: 'Colosseum' };
                        log(`the consoles picked different rooms: 3DS ${roomName[met.mixed.vc]}, Game Boy ${roomName[met.mixed.gb]}`);
                        Object.assign(run, {
                            headline: 'The consoles picked different rooms',
                            hint: 'Exit the Cable Club on both consoles, then try again with the same room.', tone: 'bad',
                        });
                        Object.assign(run.gb, {
                            headline: 'The consoles picked different rooms',
                            hint: 'Exit the Cable Club on both consoles, then try again with the same room.', tone: 'bad',
                        });
                        host.render();
                        return;
                    }
                    if (met.choice === 'cancel') {
                        Object.assign(run, { headline: 'Cancelled at the Cable Club menu', hint: '', tone: '' });
                        Object.assign(run.gb, { headline: 'Cancelled at the Cable Club menu', hint: '', tone: '' });
                        log('both consoles cancelled at the Cable Club menu');
                        return;
                    }
                    kind = met.choice === 'battle' ? 'battle' : 'link';
                    game = met.game;
                    if (kind === 'battle') {
                        if (!adapter.passive) {
                            throw new Error('A Gen 1 battle with a stock cartridge needs GB-Link firmware 3.0 or newer for passive link mode.');
                        }
                        const found = await roomSeed(board, run);
                        if (!found) return;
                        if (!found.ok) {
                            throw new Error('The ESP32 board cannot tell this page the 3DS session’s battle seed. Update its firmware to 2.3.5 or newer.');
                        }
                        ({ seed, session } = found);
                    }
                    log(`both consoles entered the ${ROOMS[kind]}`);
                    Object.assign(run, {
                        headline: kind === 'battle' ? 'Picked the Colosseum' : 'Picked the Trade Center',
                        hint: '',
                    });
                    Object.assign(run.gb, {
                        headline: kind === 'battle' ? 'Go to the battle table on the Game Boy' : 'Go to the Trade Center on the Game Boy',
                        hint: '',
                    });
                    host.render();
                }
                run.kind = kind;
                const [ws, gbWs] = joinRoom(m.WebSocketClient, gen, kind === 'battle');
                ws.debug = gbWs.debug = verbose();
                const inRoom = Boolean(game);
                const lang = gameLanguage(room, log);
                const protocol = playerCode(m, connection, ws, { gen, kind, lang, vc: true, log, game });
                const gbProtocol = playerCode(m, gbLink, gbWs, { gen, kind, lang: gbLanguage(lang), vc: false, log: gbLog, inRoom });
                if (gen === 1 && kind === 'battle') {
                    const { Gen1CartBattle } = await import('../../src/services/Gen1CartBattle.js?v=112');
                    const cartBattle = new Gen1CartBattle({
                        gbLink,
                        seed,
                        session,
                        language: gbProtocol.language,
                        entry: 'colosseum',
                        stopped: () => Boolean(run.stopped),
                        log: gbLog,
                        onStatus: (side, view) => {
                            Object.assign(side === 'gb' ? run.gb : run, view);
                            renderRun(run.what);
                        },
                    });
                    cartBattle.attach(protocol, gbProtocol);
                    run.cartBattle = cartBattle;
                }
                const players = [protocol, gbProtocol];
                Object.assign(run, { players, sockets: [ws, gbWs] });
                if (!inRoom) run.gb.headline = 'Go to the Cable Club on the Game Boy';
                else Object.assign(run.gb, {
                    headline: gen === 1 && kind === 'battle' ? 'Sit at the battle table on the Game Boy'
                        : kind === 'battle' ? 'Sit at the battle table on the Game Boy' : 'Walk to the trade table on the Game Boy',
                    hint: '',
                });
                follow(run, protocol, run, '3DS');
                follow(run, gbProtocol, run.gb, 'Game Boy');
                log(gen === 1 && kind === 'battle'
                    ? 'its Gen 1 battle uses the stock-cartridge RNG payload with the Game Boy on the GB-Link'
                    : `its ${GAMES[gen]} ${kind === 'battle' ? 'battles' : 'trades'} with the Game Boy on the GB-Link${adapter.passive ? '' : ' (its firmware has no passive mode: both games play Player 2 in battles)'}`);
                host.render();
                // The first player to stop ends both; what the other says as it stops is not why
                let settled = false;
                let failure = null;
                await Promise.all(players.map((player, index) => player.startTrade()
                    .then(() => {}, (error) => { if (!settled) failure = { index, error }; })
                    .finally(() => {
                        settled = true;
                        for (const each of players) each.stopTrade = true;
                    })));
                if (failure && !run.stopped) {
                    const gbSide = failure.index === 1;
                    (gbSide ? gbLog : log)(`stopped: ${host.describe(failure.error)}`);
                    const view = gbSide ? run.gb : run;
                    view.headline = gbSide ? `The link to the Game Boy stopped: ${host.describe(failure.error)}` : startError(failure.error);
                    view.hint = '';
                    view.tone = 'bad';
                }
            } catch (error) {
                log(`stopped: ${host.describe(error)}`);
                run.headline = startError(error);
                run.hint = '';
                run.tone = 'bad';
            } finally {
                run.wake?.();
                endTurnWait(run);
                await run.cartBattle?.stop();
                await connection.stop();
                await run.gbLink?.stop();
                for (const player of run.players) player.stopVEC2Flood?.();
                for (const socket of run.sockets) if (socket.isConnected) socket.disconnect();
                if (s.run === run) {
                    s.run = null;
                    const view = run.gb.tone === 'bad' ? run.gb : run;
                    s.notes.computer = run.stopped ? { text: 'Stopped.', tone: '' } : { text: view.headline, tone: view.tone === 'good' ? '' : view.tone };
                }
                host.done();
                host.render();
            }
        })();
    }

    // The 3DS's room once the board has joined it: { gen, commId (null from firmware before 2.3.1), session, seeds, seed },
    // or null if the run ends first. The event that joins the room may precede the host's seed, so seed is re-read when needed.
    function joinedRoom(board, run) {
        return new Promise((resolve) => {
            const snapshot = (state) => ({
                gen: state.gen,
                commId: state.commId,
                session: state.session,
                seeds: state.seeds,
                seed: state.seed,
            });
            const check = () => {
                const state = board.state;
                if (state?.room === ROOM.JOINED && (state.gen === 1 || state.gen === 2)) finish(snapshot(state));
            };
            const finish = (room) => {
                board.removeEventListener('state', check);
                board.removeEventListener('disconnected', gone);
                run.wake = null;
                resolve(room);
            };
            const gone = () => finish(null);
            board.addEventListener('state', check);
            board.addEventListener('disconnected', gone);
            run.wake = gone;
            check();
        });
    }

    // A Gen 1 3DS battle seed is a property of the wireless session. Firmware before 2.3.5 cannot report it.
    function roomSeed(board, run) {
        return new Promise((resolve) => {
            const check = () => {
                const state = board.state;
                if (state?.room !== ROOM.JOINED) return;
                if (state.seeds === false) return finish({ ok: false, oldFirmware: true });
                if (state.seed !== null && state.seed !== undefined) {
                    finish({ ok: true, seed: state.seed >>> 0, session: state.session });
                }
            };
            const finish = (value) => {
                board.removeEventListener('state', check);
                board.removeEventListener('disconnected', gone);
                run.wake = null;
                resolve(value);
            };
            const gone = () => finish(null);
            board.addEventListener('state', check);
            board.addEventListener('disconnected', gone);
            run.wake = gone;
            check();
        });
    }

    // Nothing more goes on: every player stops and leaves its room or server
    function halt(run) {
        run.stopped = true;
        run.wake?.();
        for (const player of run.players) player.stopTrade = true;
        for (const socket of run.sockets) {
            socket.onDisconnect = null;
            if (socket.isConnected) socket.disconnect();
        }
    }

    async function stopRun(note = 'Stopped.') {
        const run = s.run;
        if (!run) return;
        halt(run);
        await Promise.race([run.done, new Promise((resolve) => setTimeout(resolve, 3000))]);
        if (s.run === run) s.run = null;
        s.notes[run.what] = { text: note, tone: '' };
        host.log('3ds', 'stopped');
        host.render();
    }

    // A device the run needs went away: it ends now, with `note` as the reason
    function dropRun(note) {
        const run = s.run;
        if (!run) return;
        halt(run);
        run.gbLink?.release();
        s.run = null;
        s.notes[run.what] = { text: note, tone: 'bad' };
    }

    function startTurnWait(run, seconds) {
        endTurnWait(run);
        const total = Math.max(1, Math.ceil(seconds));
        run.turn = { left: total, timer: setInterval(() => {
            if (run.turn && run.turn.left > 1) run.turn.left -= 1;
            renderRun(run.what);
        }, 1000) };
        renderRun(run.what);
    }

    function endTurnWait(run) {
        if (!run.turn) return;
        clearInterval(run.turn.timer);
        run.turn = null;
        renderRun(run.what);
    }

    // ------------------------------------------------------------ the game in this page

    async function emulator() {
        if (s.emu) return s.emu;
        const modules = await loadEmulator();
        const emu = await modules.GameBoyEmulator.create();
        const input = new modules.EmulatorInput(emu, {
            isActive: () => host.path() === 'vc-emu' && Boolean(s.game),
            touchArea: $('vc-emu-touch'),
            onGesture: startSound,
        });
        input.attach();
        emu.onSaveChange = (save) => {
            if (!s.game) return;
            s.unsaved = true;
            const id = s.game.id;
            modules.GameStore.updateSave(id, save).then(refreshKept);
            renderEmu();
        };
        s.emu = { emulator: emu, input, modules };
        return s.emu;
    }

    // Browsers start sound only after a key or touch of the player's.
    function startSound() {
        const emu = s.emu?.emulator;
        if (!emu) return;
        emu.setVolume(s.muted ? 0 : 1);
        emu.enableAudio().catch(() => {});
    }

    async function refreshKept() {
        const modules = await loadEmulator();
        s.kept = await modules.GameStore.list();
        renderEmu();
    }

    // Starts a game from its ROM and the save to start from (null for none). Returns whether it started.
    async function play({ id, name, rom, save, saveSize = 0, unsaved = false }) {
        if (s.emuStarting) return false;
        if (s.link || s.starting === 'emu') {
            s.emuNote = { text: 'Stop the link in step 3 before changing the game or its save.', tone: 'warn' };
            renderEmu();
            return false;
        }
        s.emuStarting = true;
        s.emuNote = null;
        renderEmu();
        let started = false;
        try {
            const { emulator: emu, modules } = await emulator();
            const info = modules.identifyRom(rom);
            if (!info) throw new Error('This ROM is not Pokémon Red, Blue, Green, Yellow, Gold, Silver or Crystal.');
            if (s.game) emu.checkSave();
            emu.stop();
            // Gen 1 shows the colors the games made for the Super Game Boy. A Gen 2 save without clock data starts the game's
            // clock at this computer's time.
            if (!emu.load(rom, modules.withLocalClock(rom, save, info), { sgb: info.gen === 1 })) throw new Error('The emulator could not start this game.');
            id ??= modules.gameId(rom);
            s.game = { id, name, rom, info, saveSize };
            s.unsaved = unsaved;
            emu.attachCanvas($('vc-emu-screen'));
            if (host.path() === 'vc-emu') emu.start();
            startSound();
            await modules.GameStore.put({ id, name, info, rom, save: emu.getSave(), saveSize, unsaved });
            s.kept = await modules.GameStore.list();
            host.log('emulator', `playing ${modules.gameTitle(info)}`);
            started = true;
        } catch (error) {
            s.emuNote = { text: host.describe(error), tone: 'bad' };
        } finally {
            s.emuStarting = false;
            host.render();
        }
        return started;
    }

    // ROM and save files chosen or dropped on the card. A ROM without a save carries on from the save kept for it here.
    async function onFiles(files) {
        const list = [...(files ?? [])];
        let romFile = list.find((file) => ROM_FILE.test(file.name));
        let saveFile = list.find((file) => SAVE_FILE.test(file.name));
        for (const file of list) {
            if (file === romFile || file === saveFile) continue;
            if (!romFile && file.size > 0x10000) romFile = file;
            else if (!saveFile && file.size <= 0x10000) saveFile = file;
        }
        if (!romFile && !saveFile) return;
        s.emuNote = null;
        if (!romFile) {
            if (s.game) await loadSave(saveFile);
            else s.emuNote = { text: 'Choose the game\'s ROM (.gb or .gbc) together with its save.', tone: 'warn' };
            renderEmu();
            return;
        }
        if (romFile.size > 8 * 1024 * 1024) {
            s.emuNote = { text: 'That file is too big to be a Game Boy ROM.', tone: 'bad' };
            renderEmu();
            return;
        }
        const { modules } = await emulator();
        const rom = new Uint8Array(await romFile.arrayBuffer());
        const name = romFile.name.replace(ROM_FILE, '');
        const id = modules.gameId(rom);
        const kept = await modules.GameStore.get(id);
        if (saveFile) {
            const save = new Uint8Array(await saveFile.arrayBuffer());
            await play({ id, name, rom, save, saveSize: save.length });
        } else if (kept?.save) {
            await play({ id, name, rom, save: kept.save, saveSize: kept.saveSize, unsaved: kept.unsaved });
        } else {
            await play({ id, name, rom, save: null });
            if (s.game) {
                s.emuNote = { text: 'No save: the game starts without one. Load a save adds your .sav.', tone: 'warn' };
                renderEmu();
            }
        }
    }

    async function loadSave(file) {
        if (!s.game || !file) return;
        if (ROM_FILE.test(file.name)) {
            s.emuNote = { text: 'That is a ROM, not a save file. Change game switches games.', tone: 'bad' };
            return;
        }
        if (!file.size || file.size > MAX_SAVE) {
            s.emuNote = { text: `${file.name} doesn't look like a Game Boy save.`, tone: 'bad' };
            return;
        }
        const save = new Uint8Array(await file.arrayBuffer());
        const { id, name, rom } = s.game;
        await play({ id, name, rom, save, saveSize: save.length });
    }

    async function playKept(id) {
        if (s.game?.id === id) return;
        const { modules } = await emulator();
        const kept = await modules.GameStore.get(id);
        if (!kept) {
            s.emuNote = { text: 'This game is no longer kept in the browser. Choose its ROM again.', tone: 'warn' };
            await refreshKept();
            return;
        }
        await play({ id, name: kept.name, rom: kept.rom, save: kept.save, saveSize: kept.saveSize, unsaved: kept.unsaved });
    }

    // Same format as the save that was loaded: a cartridge dump stays without the clock data.
    function trimmed(save, saveSize) {
        return saveSize && save.length > saveSize ? save.slice(0, saveSize) : save;
    }

    function download(name, save) {
        const url = URL.createObjectURL(new Blob([save], { type: 'application/octet-stream' }));
        const link = document.createElement('a');
        link.href = url;
        link.download = `${name}.sav`;
        link.click();
        setTimeout(() => URL.revokeObjectURL(url), 1000);
        host.log('emulator', `downloaded the save of ${name}`);
    }

    async function downloadSave() {
        const game = s.game;
        if (!game || !s.emu) return;
        s.emu.emulator.checkSave();
        download(game.name, trimmed(s.emu.emulator.getSave(), game.saveSize));
        s.unsaved = false;
        await s.emu.modules.GameStore.markDownloaded(game.id);
        await refreshKept();
    }

    async function downloadKept(id) {
        const { modules } = await emulator();
        const kept = await modules.GameStore.get(id);
        if (!kept?.save?.length) return;
        download(kept.name, trimmed(kept.save, kept.saveSize));
        await modules.GameStore.markDownloaded(id);
        await refreshKept();
    }

    async function removeKept(id) {
        if (s.game?.id === id) return;
        const { modules } = await emulator();
        await modules.GameStore.remove(id);
        await refreshKept();
    }

    // Back to the list of games; the save stays kept.
    async function changeGame() {
        if (s.link || s.starting === 'emu' || !s.emu) return;
        setFull(false);
        s.emu.emulator.checkSave();
        s.emu.emulator.unload();
        s.game = null;
        s.emuNote = null;
        await refreshKept();
        host.render();
    }

    function setFull(full) {
        s.full = full;
        $('vc-emu-game').classList.toggle('full', full);
        if (full) $('vc-emu-game').requestFullscreen?.().catch(() => {});
        else if (document.fullscreenElement) document.exitFullscreen().catch(() => {});
        renderEmu();
    }

    // ------------------------------------------------------------ the game linked with the 3DS

    function emuLinkBlocker() {
        if (s.link || s.starting) return null;
        if (s.run) return 'The 3DS is already linked. Stop that first.';
        if (!s.game) return 'Start a game in step 2.';
        return host.boardBlocker('emu');
    }

    async function startEmuLink() {
        if (busy() || emuLinkBlocker()) return;
        const board = await readyBoard('emu');
        if (!board) return;
        const game = s.game;
        if (!game) {
            s.starting = null;
            host.render();
            return;
        }
        const rom = game.rom;
        const title = String.fromCharCode(...rom.subarray(0x134, 0x144)).replace(/\0[\s\S]*$/, '');
        const link = new s.emu.modules.VcEmulatorLink(board, s.emu.emulator);
        watch(board);
        try {
            await link.start({ title, log: verbose() });
        } catch (error) {
            unwatch();
            s.starting = null;
            s.notes.emu = { text: startError(error), tone: 'bad' };
            host.render();
            return;
        }
        s.link = link;
        s.starting = null;
        s.emu.emulator.start();
        host.log('3ds', `${s.emu.modules.gameTitle(game.info)} in this page is linked with the 3DS`);
        host.render();
    }

    async function stopEmuLink(note = 'Stopped.') {
        const link = s.link;
        if (!link) return;
        s.link = null;
        await link.stop().catch(() => {});
        unwatch();
        s.notes.emu = { text: note, tone: '' };
        host.log('3ds', 'the game in this page is no longer linked with the 3DS');
        host.render();
    }

    function emuLinkView() {
        if (!s.link) return null;
        const state = s.boardState;
        if (!state || state.room === ROOM.SCAN) {
            return { headline: 'Looking for the 3DS\'s room', hint: 'Open a room in the 3DS\'s Cable Club, and talk to the receptionist in this page\'s game.', tone: '' };
        }
        if (state.room !== ROOM.JOINED) return { headline: 'Joining the 3DS\'s room…', hint: '', tone: '' };
        return { headline: 'Linked with the 3DS', hint: `Gen ${state.gen}, wireless channel ${state.channel}. Keep this tab open while you play.`, tone: 'good' };
    }

    // ------------------------------------------------------------ drawing

    function setIcon(button, icon, label, title) {
        if (button.dataset.icon !== icon) {
            button.innerHTML = ICONS[icon];
            button.dataset.icon = icon;
        }
        button.setAttribute('aria-label', label);
        button.title = title;
    }

    function text(tag, className, value) {
        const element = document.createElement(tag);
        element.className = className;
        element.textContent = value;
        return element;
    }

    // Rebuilt only when it changes, so a Remove that waits for its second click stays armed.
    let keptShown = '';
    function renderKept() {
        $('vc-emu-kept').hidden = !s.kept.length;
        const shown = JSON.stringify([s.emuStarting, s.kept.map((kept) => [kept.id, Boolean(kept.save?.length), kept.unsaved])]);
        if (shown === keptShown) return;
        keptShown = shown;
        const title = (kept) => (kept.info && emulatorModules ? emulatorModules.gameTitle(kept.info) : kept.name);
        $('vc-emu-kept-list').replaceChildren(...s.kept.map((kept) => {
            const item = document.createElement('li');
            const copy = document.createElement('div');
            copy.className = 'backup-copy';
            copy.append(text('p', 'backup-name', title(kept)));
            const meta = !kept.save?.length ? 'No save yet' : kept.unsaved ? 'Saved since its save file was last downloaded' : 'Save file up to date';
            copy.append(text('p', 'backup-meta', meta));
            const actions = document.createElement('div');
            actions.className = 'actions';
            const button = (label, action, primary = false) => {
                const element = document.createElement('button');
                element.type = 'button';
                element.textContent = label;
                if (primary) element.className = 'primary';
                element.disabled = s.emuStarting;
                element.addEventListener('click', action);
                actions.append(element);
            };
            button('Play', () => playKept(kept.id), true);
            if (kept.save?.length) button('Save file', () => downloadKept(kept.id));
            button('Remove', (event) => host.twice(event.currentTarget, kept.unsaved ? 'Click again: its save was not downloaded' : 'Click again to remove it', () => removeKept(kept.id)));
            item.append(copy, actions);
            return item;
        }));
    }

    function renderEmu() {
        const game = s.game;
        const linking = Boolean(s.link || s.starting === 'emu');
        $('vc-emu-pick').hidden = Boolean(game);
        $('vc-emu-game').hidden = !game;
        $('vc-emu-files').disabled = s.emuStarting;
        renderKept();
        const title = game ? s.emu.modules.gameTitle(game.info) : '';
        $('vc-emu-sub').textContent = game ? `${title}.` : 'Pokémon Red, Blue, Yellow, Gold, Silver or Crystal, dumped from your own cartridge, in any language.';
        setIcon($('vc-emu-sound'), s.muted ? 'soundOff' : 'soundOn', 'Sound', s.muted ? 'Sound: off' : 'Sound: on');
        $('vc-emu-sound').setAttribute('aria-pressed', String(!s.muted));
        const fullLabel = s.full ? 'Exit full screen' : 'Full screen';
        setIcon($('vc-emu-full'), s.full ? 'exitFull' : 'enterFull', fullLabel, fullLabel);
        $('vc-emu-unsaved').hidden = !s.unsaved;
        for (const id of ['vc-emu-load-save', 'vc-emu-reset', 'vc-emu-change']) {
            $(id).disabled = linking;
            $(id).title = linking ? 'Stop the link in step 3 first.' : '';
        }
        host.setLine('vc-emu-status', s.emuNote?.text ?? (s.emuStarting ? 'Starting the game…' : ''), s.emuNote?.tone ?? '');
        $('vc-emu-dot').className = `dot ${s.emuStarting ? 'busy' : game ? 'good' : ''}`.trim();
        renderEmuLink();
    }

    function renderEmuLink() {
        const view = emuLinkView();
        const blocker = emuLinkBlocker();
        $('vc-emu-session').hidden = !view;
        if (view) {
            $('vc-emu-headline').textContent = view.headline;
            $('vc-emu-hint').textContent = view.hint;
            $('vc-emu-session').className = `session ${view.tone}`.trim();
        }
        $('vc-emu-link-dot').className = `dot ${s.starting === 'emu' ? 'busy' : view ? (view.tone === 'good' ? 'good' : 'busy') : ''}`.trim();
        $('vc-emu-link-start').hidden = Boolean(s.link);
        $('vc-emu-link-start').disabled = Boolean(blocker) || busy();
        $('vc-emu-link-stop').hidden = !s.link;
        const note = s.notes.emu;
        if (s.link) host.setLine('vc-emu-link-status', 'Carrying the link. Keep this tab open.', 'good');
        else if (note) host.setLine('vc-emu-link-status', note.text, note.tone);
        else host.setLine('vc-emu-link-status', blocker ?? 'Ready.');
    }

    // Through this computer the 3DS's room picks the generation. Korea got Gold and Silver only: with Gen 1 picked, Korean is one of
    // them in the Time Capsule, which trades as Gen 1 with the other languages' games.
    function renderGamePick(prefix) {
        const locked = busy();
        const select = $(`${prefix}-language`);
        const gen1 = prefix !== 'vc-computer' && s.gen === 1;
        select.querySelector(`option[value="${KOREAN}"]`).textContent = gen1 ? 'Korean (Time Capsule)' : 'Korean';
        select.value = String(language());
        select.disabled = locked;
        if (prefix === 'vc-computer') {
            $('vc-computer-gb-language').value = String(gbLanguage());
            $('vc-computer-gb-language').disabled = locked;
            return;
        }
        for (const button of $(`${prefix}-gen`).children) {
            button.setAttribute('aria-pressed', String(Number(button.dataset.gen) === s.gen));
            button.disabled = locked;
        }
    }

    function runStatus(run) {
        if (run.what !== 'computer') return { text: 'Linked through the board. Keep this tab open.', tone: 'good' };
        if (!run.gen) return { text: 'Waiting for the 3DS’s room. Keep this tab open.', tone: '' };
        if (!run.kind) return { text: `Waiting for a pick at the Cable Club menu in ${GAMES[run.gen]}. Keep this tab open.`, tone: '' };
        return { text: `Carrying the ${run.kind === 'battle' ? 'battle' : 'trade'} for ${GAMES[run.gen]}. Keep this tab open.`, tone: 'good' };
    }

    function renderRun(what) {
        renderGamePick(`vc-${what}`);
        const run = s.run?.what === what ? s.run : null;
        const blocker = runBlocker(what);
        const tone = !run ? '' : !run.gb ? run.tone
            : run.tone === 'bad' || run.gb.tone === 'bad' ? 'bad' : run.tone === 'good' && run.gb.tone === 'good' ? 'good' : '';
        $(`vc-${what}-session`).hidden = !run;
        if (run) {
            $(`vc-${what}-headline`).textContent = run.headline;
            $(`vc-${what}-hint`).textContent = run.hint;
            if (run.gb) {
                $(`vc-${what}-gb-headline`).textContent = run.gb.headline;
                $(`vc-${what}-gb-hint`).textContent = run.gb.hint;
            }
            $(`vc-${what}-session`).className = `session ${tone}`.trim();
            const progress = run.progress;
            $(`vc-${what}-progress`).hidden = !progress;
            $(`vc-${what}-progress-label`).hidden = !progress;
            if (progress) {
                $(`vc-${what}-progress`).firstElementChild.style.width = `${Math.round((progress.done / Math.max(1, progress.total)) * 100)}%`;
                $(`vc-${what}-progress-label`).textContent = `${progress.label}: ${progress.done} / ${progress.total}`;
            }
        }
        // The Game Boy tab's dot shows the board on its own (app.js) unless this page carries the link
        const dot = `dot ${s.starting === what ? 'busy' : run ? (tone === 'bad' ? 'bad' : tone === 'good' ? 'good' : 'busy') : ''}`.trim();
        if (what !== 'computer') $(`vc-${what}-dot`).className = dot;
        else if (run || s.starting === what) $('vc-gb-dot').className = dot;
        $(`vc-${what}-start`).hidden = Boolean(run);
        $(`vc-${what}-start`).disabled = Boolean(blocker) || busy();
        $(`vc-${what}-stop`).hidden = !run;
        const note = s.notes[what];
        if (run) host.setLine(`vc-${what}-status`, runStatus(run).text, runStatus(run).tone);
        else if (note) host.setLine(`vc-${what}-status`, note.text, note.tone);
        else host.setLine(`vc-${what}-status`, blocker ?? 'Ready.');
        if (what === 'pool') return;
        if (what === 'online') {
            for (const button of $('vc-online-kind').children) {
                const off = button.dataset.kind === 'battle' && koreanCapsule();
                button.setAttribute('aria-pressed', String(button.dataset.kind === onlineKind()));
                button.disabled = busy() || off;
                button.title = off ? 'The Time Capsule only trades.' : '';
            }
            $('vc-room').disabled = busy();
            $('vc-room-new').disabled = busy();
        }
        const turn = run?.turn;
        $(`vc-${what}-turn`).hidden = !turn;
        if (turn) $(`vc-${what}-turn-text`).textContent = `The next turn starts in ${turn.left} s.`;
    }

    function renderOptions() {
        $('vc-max-level').value = settings.get('maxLevel');
        $('vc-eggs').checked = Boolean(settings.get('convertToEggs'));
        $('vc-sanity').checked = Boolean(settings.get('doSanityChecks'));
        $('vc-profanity').checked = Boolean(settings.get('profanityFilter'));
        $('vc-trade-names').checked = Boolean(settings.get('tradeDefaultPokemonNames'));
        $('vc-battle-names').checked = Boolean(settings.get('battleDefaultPokemonNames'));
        $('vc-turn-time').value = settings.get('battleTurnTime');
        const server = settings.get('serverUrl');
        if (document.activeElement !== $('vc-server')) $('vc-server').value = server;
        $('vc-server-reset').hidden = server === SettingsManager.DEFAULTS.serverUrl;
        $('vc-verbose').checked = verbose();
        for (const id of ['vc-max-level', 'vc-eggs', 'vc-sanity', 'vc-profanity', 'vc-trade-names', 'vc-battle-names', 'vc-turn-time', 'vc-server']) $(id).disabled = busy();
    }

    function render() {
        renderEmu();
        renderRun('pool');
        renderRun('online');
        renderRun('computer');
        renderOptions();
    }

    // ------------------------------------------------------------ wiring

    function chooseGen(gen) {
        if (busy() || ![1, 2].includes(gen)) return;
        s.gen = gen;
        host.remember(GEN_STORE, String(gen));
        render();
    }

    function wire() {
        for (const prefix of ['vc-pool', 'vc-online', 'vc-computer']) {
            $(`${prefix}-gen`)?.addEventListener('click', (event) => chooseGen(Number(event.target.closest('[data-gen]')?.dataset.gen)));
            $(`${prefix}-language`).addEventListener('change', (event) => { settings.set('language', Number(event.target.value)); render(); });
            $(`${prefix}-start`).addEventListener('click', () => (prefix === 'vc-computer' ? startComputer() : startRun(prefix.slice(3))));
            $(`${prefix}-stop`).addEventListener('click', () => stopRun());
        }
        $('vc-computer-gb-language').addEventListener('change', (event) => { host.remember(GB_LANGUAGE_STORE, event.target.value); render(); });
        $('vc-online-kind').addEventListener('click', (event) => {
            const kind = event.target.closest('[data-kind]')?.dataset.kind;
            if (busy() || !['link', 'battle'].includes(kind)) return;
            s.kind = kind;
            host.remember(KIND_STORE, kind);
            render();
        });
        $('vc-room').value = host.remembered(ROOM_STORE) ?? '';
        $('vc-room').addEventListener('input', () => renderRun('online'));
        $('vc-room-new').addEventListener('click', () => {
            $('vc-room').value = Math.floor(Math.random() * 100000).toString().padStart(5, '0');
            renderRun('online');
        });
        for (const what of ['online', 'computer']) {
            $(`vc-${what}-turn-now`).addEventListener('click', () => { for (const player of s.run?.players ?? []) player.skipTurnWait?.(); });
        }

        const number = (id, key, low, high) => $(id).addEventListener('change', (event) => {
            const value = Math.round(Number(event.target.value));
            if (Number.isFinite(value)) settings.set(key, Math.min(high, Math.max(low, value)));
            renderOptions();
        });
        number('vc-max-level', 'maxLevel', 5, 100);
        number('vc-turn-time', 'battleTurnTime', 0, 600);
        const check = (id, key) => $(id).addEventListener('change', (event) => { settings.set(key, event.target.checked); renderOptions(); });
        check('vc-eggs', 'convertToEggs');
        check('vc-sanity', 'doSanityChecks');
        check('vc-profanity', 'profanityFilter');
        check('vc-trade-names', 'tradeDefaultPokemonNames');
        check('vc-battle-names', 'battleDefaultPokemonNames');
        check('vc-verbose', 'verbose');
        $('vc-server').addEventListener('change', (event) => {
            settings.set('serverUrl', event.target.value.trim() || SettingsManager.DEFAULTS.serverUrl);
            renderOptions();
        });
        $('vc-server-reset').addEventListener('click', () => { settings.set('serverUrl', SettingsManager.DEFAULTS.serverUrl); renderOptions(); });

        $('vc-emu-files').addEventListener('change', (event) => {
            onFiles(event.target.files);
            event.target.value = '';
        });
        const card = $('vc-emu-card'), drop = $('vc-emu-drop');
        for (const name of ['dragenter', 'dragover']) card.addEventListener(name, (event) => { event.preventDefault(); drop.classList.add('over'); });
        for (const name of ['dragleave', 'drop']) card.addEventListener(name, (event) => { event.preventDefault(); drop.classList.remove('over'); });
        card.addEventListener('drop', (event) => onFiles(event.dataTransfer?.files));
        $('vc-emu-sound').addEventListener('click', () => {
            s.muted = !s.muted;
            startSound();
            renderEmu();
        });
        $('vc-emu-full').addEventListener('click', () => setFull(!s.full));
        document.addEventListener('fullscreenchange', () => { if (!document.fullscreenElement && s.full) setFull(false); });
        document.addEventListener('keydown', (event) => { if (event.key === 'Escape' && s.full) setFull(false); });
        $('vc-emu-save').addEventListener('click', downloadSave);
        $('vc-emu-load-save').addEventListener('click', (event) => {
            if (!s.unsaved) $('vc-emu-save-file').click();
            else host.twice(event.currentTarget, 'Click again: the save was not downloaded', () => $('vc-emu-save-file').click());
        });
        $('vc-emu-save-file').addEventListener('change', async (event) => {
            const file = event.target.files?.[0];
            event.target.value = '';
            if (file) await loadSave(file);
            renderEmu();
        });
        $('vc-emu-reset').addEventListener('click', (event) => host.twice(event.currentTarget, 'Click again to switch the game off and on', () => s.emu?.emulator.reset()));
        $('vc-emu-change').addEventListener('click', changeGame);
        $('vc-emu-link-start').addEventListener('click', startEmuLink);
        $('vc-emu-link-stop').addEventListener('click', () => stopEmuLink());
        // The game's save is kept now rather than at its next check, as the tab may not come back.
        document.addEventListener('visibilitychange', () => { if (document.hidden && s.game) s.emu?.emulator.checkSave(); });
    }

    wire();
    render();
    // The games kept in this browser show once the 3DS side is opened.
    let keptRead = false;

    return {
        render,
        busy,
        // Which tab shows: the game plays only while its own does, or while it is linked.
        onPath(path) {
            if (path.startsWith('vc-') && !keptRead) {
                keptRead = true;
                refreshKept().catch(() => {});
            }
            const emu = s.emu?.emulator;
            if (!emu || !s.game) return;
            if (path === 'vc-emu' || s.link) emu.start();
            else emu.stop();
        },
        // Ends whatever links with the 3DS, before the board leaves its 3DS mode.
        async stopAll(note) {
            await stopEmuLink(note);
            await stopRun(note);
        },
        // The board went away: nothing more goes to it.
        boardGone(note) {
            if (s.link) {
                s.link.stop().catch(() => {});
                s.link = null;
                s.notes.emu = { text: note, tone: 'bad' };
            }
            dropRun(note);
            s.starting = null;
            unwatch();
        },
        // The GB-Link went away, or is about to: a Game Boy through this computer is no longer linked.
        adapterGone(note) {
            if (s.run?.what !== 'computer') return;
            dropRun(note);
            host.render();
        },
        usesAdapter: () => s.run?.what === 'computer' || s.starting === 'computer',
        pageHidden() {
            if (s.game) s.emu?.emulator.checkSave();
        },
    };
}
