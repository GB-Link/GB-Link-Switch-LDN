# Web client

The page at <https://switch.gblink.io>. It installs the firmware on both boards, stores
the Switch keys on the ESP32, and then either carries the link between the boards, plays
a game in its own emulator, trades with the Switch by itself, or sends it Mystery Gifts.
Its 3DS side does the same for the 3DS's Virtual Console games. It is a plain static site
with no build step and no server.

## Modes

Pick the console at the top of the page, then a mode, or open `#gba`, `#emu`, `#switch`,
`#celio` or `#gift` (Nintendo Switch), or `#vc-gb`, `#vc-emu`, `#vc-pool` or `#vc-online`
(3DS) directly.

**GBA to Switch** (ESP32 board, with a GB-Link adapter or wired to a link cable)

1. **ESP32 board:** install the firmware and drop your `prod.keys` on the page.
2. **GB-Link adapter:** install the firmware the page offers. Ruby and Sapphire need
   firmware 3.0.0 or newer. Skipped when the ESP32 board is wired to a link cable itself.
3. **Play:** standalone (a XIAO in the GB-Link's expansion port, three wires to the
   GB-Link, or the board wired to a link cable with no GB-Link), or leave both boards on
   USB and let the page pass the traffic between them. For Ruby and Sapphire, pick them here: the page links the game
   by cable (the adapter's mode `0x01`) and translates that link into the Switch's
   wireless, so both boards must be on USB. For Emerald and Ruby/Sapphire the page's
   National Dex bypass, when turned on, lets trades go ahead whatever either game's
   progress.

**Play in your browser** (ESP32 board only)

1. **ESP32 board:** the same as above.
2. **Game:** drop the ROM of Ruby, Sapphire, Emerald, FireRed or LeafGreen, with its
   `.sav` if you have one. Only clean dumps of the cartridges are taken, in any language
   and revision. The game and its save are kept in the browser; *Save file* downloads the
   save.
3. **Link with the Switch:** press *Start*. FireRed, LeafGreen and Emerald play with a
   Wireless Adapter plugged in, which the page carries to the board as it would a
   GB-Link's. Ruby and Sapphire play on a link cable whose other end is the page, which
   translates the link into the Switch's wireless as for a real GBA.

**PC to Switch** (ESP32 board only)

1. **ESP32 board:** the same as above.
2. **Trade:** *Wonder Trade* with the pool at <https://pokemon.gblink.io>, or *PK3
   files* from a party kept in your browser. `assets/party.json` is the party a first
   visit starts with.

The page never offers a Pokémon on its own. The Switch never tells the other side what
its player picked, so the page waits for you to choose or press *Accept trade*.

**Mystery Gift** (ESP32 board only)

1. **ESP32 board:** the same as above, with firmware 2.1.0 or later.
2. **Mystery Gift:** pick a Wonder Card, or drop a `.wc3` file of your own on the card,
   and press *Start*. The page leads a group as a FireRed sharing a card; on the Switch,
   MYSTERY GIFT, WONDER CARDS, FRIEND, then GBLINK. The card for the next Switch can
   change while the group is open.

A Switch that already has the card is sent it again only if you say so on the page. The
group stays open for one Switch after another; after a link the page had to end itself,
the board restarts and the group opens again.

Keep the tab visible while playing. Browsers slow down hidden tabs, and the game drops a
partner that stops answering.

**3DS: Game Boy** (ESP32 board, with a GB-Link adapter or wired to a link cable)

1. **ESP32 board:** install the firmware and drop Azahar's program on the page for the 3DS
   key.
2. **GB-Link adapter:** the same as for the Switch.
3. **Play:** *Through this computer*, with the GB-Link and the board both on USB: pick each
   game's language and press *Start*. The page restarts the board in its 3DS mode. Once the
   board has joined the 3DS's room, the page links the two games for that room's generation,
   and in Gold, Silver and Crystal for its Trade Center or Colosseum, as two players in a room
   on https://pokemon.gblink.io would be, with no server. In Red, Blue and Yellow both consoles
   wait at the Cable Club menu, and either player can choose first. Trade Center follows the
   normal trade path; Colosseum puts both games in the Colosseum and uses its battle table for
   the synchronized battle. For a supported stock Gen 1 cartridge battle, the page uses the
   cartridge's own Colosseum battle text routine to enter the language-specific loader,
   identifies the ROM checksum, and loads the variant's RNG overlay into unused SRAM tails.
   All catalogued
   English, French, German, Spanish, Italian and Japanese Red, Blue and Yellow variants are
   supported. This needs GB-Link firmware 3.0 or newer for passive mode and 2.3.5 or newer for
   the 3DS session seed. After *Stop* the board goes back to its Switch mode.
   *Standalone*: no computer is needed. The board, in its Switch mode, hears the 3DS's room
   and switches to its 3DS mode by itself.

**3DS: Play in this browser, Trade from this page, Online** (ESP32 board only)

1. **ESP32 board:** the same, with the 3DS key.
2. **Game**, **Trade** or **Online:** drop the ROM of Red, Blue, Yellow, Gold, Silver or
   Crystal (any language), or pick the 3DS's game and its language. Online also takes a
   room code, shared with the other player at https://pokemon.gblink.io, and Trade or
   Battle.
3. Press *Start*. The page restarts the board in its 3DS mode and drives it there until a
   Switch tab or the Game Boy tab is picked, which puts it back in its Switch mode. Pool
   and online trades and battles use the servers of https://pokemon.gblink.io.

The 3DS key is found in Azahar's program (or an `aes_keys.txt` or `keys.txt`) in the
page itself; only the key is sent to the board, and it is never read back.

The keys stay on your computer and the board. The page reads the four values it needs
from `prod.keys`, sends them to the board over USB, and does not keep or upload them.
The board never sends them back.

## Running it locally

USB access only works over `https://` or from `localhost`:

```
python3 -m http.server -d web 8000
```

Then open <http://localhost:8000> in Chrome or Edge on a computer.

| Browser | ESP32 board | GB-Link adapter |
| --- | --- | --- |
| Chrome, Edge (desktop) | yes | yes |
| Firefox 151 and later | yes | serial only; install its firmware by hand |
| Safari, phones | no | no |

On Linux:

- Add yourself to the serial group (`dialout`, or `uucp` on Arch).
- The adapter needs udev rules for WebUSB. Run `scripts/setup-linux-permissions.sh`
  from the GB-Link firmware repository, and run it again after updating the adapter to
  firmware 3.0.0, which shows up as a different USB device.
- If Chrome says the port was lost right after you used `esptool.py` or `idf.py`,
  unplug the board and plug it back in.

## Firmware images

`firmware/` holds the images the page installs, listed in `firmware/manifest.json`.
Refresh them after a build with:

```
firmware/tools/package_web.py
```

## Code

| File | |
| --- | --- |
| `js/app.js` | the page |
| `js/esp.js`, `js/wire.js` | talking to the ESP32 firmware |
| `js/gblink.js` | talking to the GB-Link adapter |
| `js/bridge.js` | passing traffic between the two boards |
| `js/flash-esp.js`, `js/flash-pico.js` | installing firmware |
| `js/keys.js` | reading `prod.keys` |
| `js/trade/` | trading without a GBA |
| `js/cable/` | Ruby and Sapphire: the adapter's cable mode and the translation to the Switch's wireless (`translator.js` is MPL-2.0, ported from [mgba_LDN](https://github.com/Gr3nSkyDragon/mgba_LDN)) |
| `js/emu/` | The page's emulator: the game and its screen, sound and keys, the games kept in the browser, its wireless adapter (`wireless.js`) and its link cable (`cable.js`); the emulator itself is built into `emulator/` from [`../emulator`](../emulator/README.md) |
| `js/vc/side.js` | the 3DS side: the game in the page linked with the 3DS, the pool and online runs, and the Game Boy through this computer |
| `js/vc/room.js`, `js/vc/gblink-connection.js` | the Game Boy through this computer: the two players' room in the page and the GB-Link as the trade code's link to the Game Boy |
| `src/services/Gen1CartBattle.js`, `src/services/Gen1BattlePayload.js` | the stock-cartridge Gen 1 battle state machine and generated ACE/overlay payload, run through `js/vc/side.js` |
| `src/`, `data/`, `emulator/mgba-gb.*` | the 3DS side's trade, battle and Game Boy emulator code and its data, copied from gb-pokemon-web by `tools/sync-pokemon-web.sh`; `src/services/GbLinkPassive.js` is maintained here with the buffered stream writer |
| `js/gift/` | Mystery Gift: the group the Switch joins as a friend, the gift exchange (from [gblink-wondercards](https://github.com/GB-Link/gblink-wondercards)) and the cards; `team.js` and `rom-checks.js` are written by `cards/build.mjs`, `verify.js` makes sure a European game is the one a card was made for, `wc3.js` reads `.wc3` files |

## Third-party code

- `vendor/esptool-js`: [esptool-js](https://github.com/espressif/esptool-js) 0.6.1,
  Apache-2.0
- `vendor/picoflash`: [picoflash](https://github.com/picoflash/picoflash), MIT,
  © Piers Finlayson
- `emulator`: [mGBA](https://mgba.io) 0.10.5, MPL-2.0 (`emulator/LICENSE-mGBA.txt`), its
  Game Boy build (`mgba-gb.*`) from gb-pokemon-web
- `src/`, `data/`: gb-pokemon-web (https://github.com/GB-Link/gb-pokemon-web), GPL-3.0
