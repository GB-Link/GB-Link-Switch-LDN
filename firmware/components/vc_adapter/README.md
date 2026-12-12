# VC-Adapter's 3DS side (vendored)

The Game Boy and 3DS Virtual Console mode of this firmware: a Game Boy or Game Boy Color
Pokémon game on the link port trades with the Virtual Console release of Red, Blue, Yellow,
Gold, Silver or Crystal on a 3DS, over the 3DS's local wireless. It comes from
[Gr3nSkyDragon/VC-Adapter](https://github.com/Gr3nSkyDragon/VC-Adapter), the first firmware
to get a real cartridge trading with a 3DS: `firmware/esp32-uds-bridge/main/` at commit
`75a02d3`.

| Files | What they do |
| --- | --- |
| `gbwrap.c`, `gbwrap.h` | Joins the 3DS's room and stands in for the cartridge's partner on the cable |
| `gbwrap/` | The link and session code from [mgba_LDN](https://github.com/Gr3nSkyDragon/mgba_LDN) (MPL-2.0, see its `README.md`) |
| `linkport.c`, `linkport.h` | The link port on this board's pins: the board clocks the cartridge |
| `radio.c`, `radio.h` | The 802.11 side: capture and raw frames |
| `keys.c`, `keys.h` | The 3DS key, stored on the board and never read back |
| `diag.c`, `diag.h`, `uds_wire.h` | Memory reports, and the message types the files above share |
| `uds_host.c`, `uds_host.h` | GB-Link's own: the board hosts a room for a 3DS to join |
| `board_cable.c`, `board_cable.h` | GB-Link's own: two boards link their cartridges as a cable would |
| `player1.c`, `player1.h` | GB-Link's own: the cartridge as the first player, clocking the link itself |
| `gblink_port.c`, `gblink_port.h` | GB-Link's own: the link port of a GB-Link, with the board in its expansion port |

The board's own start-up, console and mode choice are `common/vc_mode.c`, in place of
VC-Adapter's `main.c`.

Licence: GPL-3.0-or-later (`LICENSE`); the files in `gbwrap/` keep the MPL-2.0 their headers
give. The firmware that includes them is distributed under the AGPL-3.0.

Hosting (`uds_host.c` and the host's side of `gbwrap/uds-session.c`) is ported from PokeUDS by
Gr3nSkyDragon (AGPL-3.0), https://github.com/Gr3nSkyDragon/PokeUDS: its network, join and Virtual
Console session code, and the host's messages it replays from a retail 3DS.

## Changes for the merge

Every change from VC-Adapter is marked `GB-Link merge`, so that a newer VC-Adapter can be
copied over again with the changes carried across:

- `Kconfig` (from `Kconfig.projbuild`): the link port is allowed on every chip the firmware
  builds for, and on by default. Its pins default to the ones the Switch side's adapter uses
  on the same chip, so one cable serves both modes; on the ESP32-S3 that swaps SI and SO from
  VC-Adapter's own board. On the ESP32-C6 they are the GB-Link Wireless Adapter board's.
- `gbwrap.c`, `gbwrap.h`: on its own on the link port the board waits for the cartridge. It
  answers the cartridge's receptionist with the radio off, learns the generation from the
  cartridge's "Please wait" byte, and only then joins a room: one of that generation,
  or a few seconds later one of the other (the Time Capsule). Only the English, German,
  French, Spanish and Italian titles are joined. It also answers "Please wait" itself, so the
  cartridge never gives up waiting: Gen 1 shows its link menu and Gen 2 stays at "Please
  wait" until the 3DS has joined. A Gen 2 game is answered as the generation of the room
  it joins, which decides between the Time Capsule and the other two rooms. Once the cartridge
  leaves the Cable Club the board waits for it again with the radio off. When no room has
  turned up after a wait drawn at random between two and six seconds, the board answers a Gen 2
  game as Gen 2 and hosts a room itself, a Gen 1 game's as Red and a Gen 2 game's as Gold, and
  the 3DS joins it with Join in its link menu. Three stages are added for this, and the name
  the 3DS shows is `GBLink`. While nobody joins, the board looks at the other two channels for a
  moment every second and a half, its beacon held, and joins a room it hears there instead,
  such as a 3DS's that is hosting at the same time. Rooms that are full (two players linked in
  them) are passed over, and so for a while is a room whose host turned the board away. Two
  boards find each other the same way, one hosting and the other joining, and then pass their
  cartridges' bytes to each other as a link cable would (`board_cable.c`). When both are already
  hosting, the one with the lower address joins the other's room. A 3DS's room is always joined.
  `gbwrap_ds_room` tells whether a beacon is a 3DS's Virtual Console room, for the board's
  Nintendo Switch mode, which listens for one while it waits for a GBA. Behind a GB-Link, a
  cartridge that is the second player joins a 3DS's room for a battle as well as for a trade.
  When a 3DS's room is on the air as the cartridge reaches the receptionist, the board makes
  the cartridge the first player, as a 3DS that joins a room is, and the 3DS hosting is the
  second. Link battles need one of each: both games then use the first player's random
  numbers. The cartridge clocks the link itself from then on (`player1.c`).
- `linkport.c`, `linkport.h`: the board can also answer a byte the cartridge clocks itself, and
  can take a port with no power on pin 1 as one with a Game Boy on it
  (`linkport_assume_power`), for a 3DS mode started because a 3DS's room was heard.
  A cartridge at a Cable Club receptionist offers itself as the first player once a frame, and
  answering that offer makes it the second player, which the board's own clock alone could
  not always do. Answering it the other way makes it the first player, and the board then
  answers every byte of the session as the second player would.
  With the board in a GB-Link's expansion port, the link port is the GB-Link's
  (`gblink_port.c`): the board answers the cartridge's offer through the GB-Link's passive
  mode. A second player is then clocked through the GB-Link's active mode. For a first player
  the GB-Link stays passive, and the board keeps its replies to the cartridge's next two bytes
  queued there, worked out on a copy of the 3DS wire run ahead of the cartridge.
  On a chip with no pulse counter (the ESP32-C3) the interrupt counts one clock edge each
  time it runs.
- `gbwrap/uds-room.c` and its header: a room can be given a function that decides which
  beacons it joins, and it is told who sent the beacon, how many nodes the network has and
  takes, and its attributes.
- `radio.c`, `radio.h`: the beacon can be held back while the board hosting looks at another
  channel. On a dual-band chip (the ESP32-C5) the radio is held to 2.4 GHz.
- `gbwrap/uds-session.c` and its header: the session can also be the host's side.
- `gbwrap/uds-cable.c` and its header: the first unit can be the host's `EF` instead of `00`.
  For a cartridge that is the first player, a sync's zero bytes go out as `fd`, and a sync
  ends at the 3DS's next one when the cartridge has already gone on to it.
- `gbwrap/uds-wire.c` and its header: when the 3DS chose first in the link menu and its game
  left the menu before the cartridge's did, its next units are no longer answered with the menu
  choice. Before, the table's "Please wait" could hang when the 3DS pressed A first.
  The cartridge's party block and patch lists also open when the 3DS's last three units have
  not come yet; they are filled in. A 3DS that joins the board's room (its game is player 1)
  sends those units only after it has the board's block.
  The wire can also serve a cartridge that is the first player (`udsWireSetMaster`). Its
  random numbers go where the 3DS's game copies them from, and a reply that misses its
  byte inside a block is served with the next one, since the games skip the missed byte when
  they read the block. A menu byte that comes while the 3DS's side of a sync is still finishing
  is kept and sent once it is done. A copy of the wire can be run ahead of the cartridge
  (`udsWireCopy`), and the wire told which reply an exchange went out with (`udsWireReply`,
  `udsWireReplied`), for a link port that needs each reply before the byte ahead of it is over.
