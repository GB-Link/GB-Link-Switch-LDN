#!/bin/sh
# The 3DS side of this page plays Gen 1 and Gen 2 with the trade, battle and emulator code of the Pokémon page
# (https://github.com/GB-Link/gb-pokemon-web). Its files are copied here at the paths they have there, so that their
# own imports and the data they fetch (/data/...) resolve as they do on that page. GbLinkPassive.js is local because
# the stock-cartridge Gen 1 path adds writeBuffered().
#
# Usage: web/tools/sync-pokemon-web.sh [path to gblink-pokemon-web]   (default: next to this repository)
set -eu
web=$(cd "$(dirname "$0")/.." && pwd)
from=${1:-$web/../../gblink-pokemon-web}
from=$(cd "$from" && pwd)

files="
src/services/GSCBattling.js
src/services/GSCChecks.js
src/services/GSCJPMailConverter.js
src/services/GSCKORMailConverter.js
src/services/GSCPokemonInfo.js
src/services/GSCTrading.js
src/services/GSCTradingDataUtils.js
src/services/GSCTradingKOR.js
src/services/GSCUtils.js
src/services/RBYBattling.js
src/services/RBYCableClub.js
src/services/RBYChecks.js
src/services/RBYTrading.js
src/services/RBYTradingDataUtils.js
src/services/RBYUtils.js
src/services/SettingsManager.js
src/services/TextConversions.js
src/services/Timers.js
src/services/TradingProtocol.js
src/services/VcBattleRandom.js
src/services/VcBoard.js
src/services/VcConnection.js
src/services/VcEmulatorLink.js
src/services/VcGame.js
src/services/VcKeyFile.js
src/services/VcTrading.js
src/services/VcWire.js
src/services/WebSocketClient.js
src/emulator/audio-worklet.js
src/emulator/EmulatorInput.js
src/emulator/GameBoyEmulator.js
src/emulator/GameClock.js
src/emulator/GameStore.js
src/emulator/RomInfo.js
emulator/mgba-gb.js
emulator/mgba-gb.wasm
data/gsc_base_party.bin
"
for file in $files; do
    mkdir -p "$web/$(dirname "$file")"
    cp "$from/$file" "$web/$file"
done
for folder in data/gsc data/rby data/text; do
    mkdir -p "$web/$folder"
    cp -R "$from/$folder/." "$web/$folder/"
done
echo "copied from $from"
