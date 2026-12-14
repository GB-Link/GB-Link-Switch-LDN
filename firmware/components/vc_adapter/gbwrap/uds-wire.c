/* Copyright (c) 2026 Gr3nSkyDragon
 *
 * Licensed under the GNU General Public License, version 3 or any later version. See LICENSE at the top of this repository. */
#include <mgba/internal/gb/sio/uds-wire.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const unsigned kBlockSize[UDS_WIRE_BLOCKS] = {17, 424, 200};

// GB-Link merge: a block's size in the 3DS game's language family. Gen 2's player block is 26 units longer than Gen 1's in every
// family and is counted as Gen 1's, as it always has been here.
static unsigned _blockSize(const struct UDSWire* wire) {
	const unsigned index = wire->blockIndex % UDS_WIRE_BLOCKS;
	return index == 1 && wire->family == UDS_WIRE_FAMILY_JP ? UDS_WIRE_PLAYER_BLOCK_JP : kBlockSize[index];
}

// GB-Link merge: the byte of the run that opens the Gen 2 mail block
static uint8_t _mailRun(const struct UDSWire* wire) {
	return wire->family == UDS_WIRE_FAMILY_KR ? UDS_WIRE_MAIL_PREAMBLE_KR : UDS_WIRE_MAIL_PREAMBLE_BYTE;
}
// GB-Link merge: how many of a player block's or patch lists' last units may be missing when the cartridge's block is let open. A 3DS
// whose game is player 1 (it joined the room) sends its random-number list without the extra fd a hosting 3DS's has, so the
// cartridge's list window ends on the first fd of the 3DS's player block, and the rest of that block is one unit short of a whole one
// [measured: 423 buffered, and the 3DS waited for our block]. Every window then reaches that much further past the 3DS's block. The
// units past it come only after the 3DS has our block; the last three of every block are its padding or the next block's preamble,
// so they are filled in.
#define UDS_WIRE_BURST_SLACK 3
// GB-Link merge: after a battle's blocks, how far our stream goes past the 3DS's units read once its PASS is over (see there)
#define UDS_WIRE_BATTLE_TAIL 2

static void _trace(struct UDSWire* wire, const char* format, ...) {
	if (!wire->cable.port.trace) {
		return;
	}
	char line[160];
	va_list args;
	va_start(args, format);
	vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	wire->cable.port.trace(wire->cable.port.context, line);
}

static bool _isSync(const struct UDSWire* wire, uint8_t byte) {
	uint8_t high = byte & 0xF0;
	return high == 0x60 || ((wire->gen2 || wire->genDetect) && (high == 0x70 || high == 0x80));
}

static bool _isMenu(uint8_t byte) {
	return (byte & 0xF0) == 0xD0;
}

// The 3DS's next unit, if one may be read now. While units are owed (sent, partner unread) the oldest of the 3DS's units are the
// partners of those and nothing else may read them.
static bool _hostUnit(struct UDSWire* wire, uint8_t* byte) {
	struct UDSUnitPort* port = &wire->cable.port;
	return !wire->cable.discardFirst && wire->readDebt == 0 && port->peek(port->context, byte);
}

static void _send(struct UDSWire* wire, uint8_t byte) {
	struct UDSUnitPort* port = &wire->cable.port;
	port->queue(port->context, byte);
	port->flush(port->context);
}

// A unit sent without reading its partner: the partner is read (and dropped) later, as the 3DS's units arrive.
static void _sendOwed(struct UDSWire* wire, uint8_t byte) {
	_send(wire, byte);
	++wire->readDebt;
}

static void _payDebt(struct UDSWire* wire) {
	struct UDSUnitPort* port = &wire->cable.port;
	uint8_t host;
	while (wire->readDebt && !wire->cable.discardFirst && port->peek(port->context, &host)) {
		port->pop(port->context, &host);
		--wire->readDebt;
		if (wire->menuEra && _isMenu(host)) {
			wire->menuHost = host;
			wire->menuHostKnown = true;
			if (host & 0x0C) {
				wire->hostPress = true;
			}
		}
	}
}

// PASS: read the 3DS's units into the receive buffer as they arrive (each read matches one unit sent while waiting).
static void _drain(struct UDSWire* wire) {
	struct UDSUnitPort* port = &wire->cable.port;
	uint8_t host;
	_payDebt(wire);
	while (!wire->readDebt && !wire->cable.discardFirst && wire->rxCount < UDS_WIRE_RX && port->peek(port->context, &host)) {
		port->pop(port->context, &host);
		wire->rx[(wire->rxHead + wire->rxCount) % UDS_WIRE_RX] = host;
		++wire->rxCount;
		if (wire->pending > 0) {
			--wire->pending;
		}
	}
}

static uint8_t _rxTake(struct UDSWire* wire) {
	uint8_t byte = wire->rx[wire->rxHead];
	wire->rxHead = (wire->rxHead + 1) % UDS_WIRE_RX;
	--wire->rxCount;
	return byte;
}

// The port the cable and the wire use counts every unit of the session in both directions (see _headPosition).
static bool _countReady(void* context) {
	struct UDSWire* wire = context;
	return wire->inner.ready(wire->inner.context);
}

// GB-Link merge: diagnostic (to be removed): the units of a receptionist's talk, each way, and a unit the session refused.
#define TRACE_UNITS 48

// GB-Link merge: diagnostic (to be removed): every unit each way by its stream position, and 1.5 s after a party exchange's patch lists a
// dump of both streams from the 3DS's random-number list on, with the positions the wire chose (T, our data, T2).
#define CAP_UNITS 2048
static uint8_t s_capOut[CAP_UNITS], s_capIn[CAP_UNITS];
static unsigned s_capFrom, s_capT1, s_capData, s_capT2;
static uint32_t s_capDueMs;
static bool s_capDue;

static void _capDump(struct UDSWire* wire, const char* name, const uint8_t* stream, unsigned from, unsigned end) {
	static const char kHex[] = "0123456789ABCDEF";
	unsigned at;
	for (at = from; at < end; at += 64) {
		char hex[129];
		unsigned i, n = end - at < 64 ? end - at : 64;
		for (i = 0; i < n; ++i) {
			uint8_t b = stream[(at + i) % CAP_UNITS];
			hex[2 * i] = kHex[b >> 4];
			hex[2 * i + 1] = kHex[b & 15];
		}
		hex[2 * n] = 0;
		_trace(wire, "cap %s %u: %s", name, at, hex);
	}
}

static void _capPoll(struct UDSWire* wire, uint32_t nowMs) {
	if (!s_capDue) {
		return;
	}
	if (!s_capDueMs) {
		s_capDueMs = (nowMs + 1500) | 1;
		return;
	}
	if ((int32_t) (nowMs - s_capDueMs) < 0) {
		return;
	}
	s_capDue = false;
	unsigned from = s_capFrom > 16 ? s_capFrom - 16 : 0;
	unsigned last = s_capT2 + 260;
	unsigned outEnd = wire->sentUnits < last ? wire->sentUnits : last;
	unsigned inEnd = wire->recvUnits < last ? wire->recvUnits : last;
	if (outEnd > from + CAP_UNITS) {
		outEnd = from + CAP_UNITS;
	}
	if (inEnd > from + CAP_UNITS) {
		inEnd = from + CAP_UNITS;
	}
	_trace(wire, "cap: list %u, T %u, our data %u, T2 %u; units %u out %u in", s_capFrom, s_capT1, s_capData, s_capT2, wire->sentUnits,
	       wire->recvUnits);
	_capDump(wire, "out", s_capOut, from, outEnd);
	_capDump(wire, "in", s_capIn, from, inEnd);
}

static bool _countQueue(void* context, uint8_t byte) {
	struct UDSWire* wire = context;
	if (!wire->inner.queue(wire->inner.context, byte)) {
		_trace(wire, "unit out %02X REFUSED by the session (%u out)", byte, wire->sentUnits);
		return false;
	}
	s_capOut[wire->sentUnits % CAP_UNITS] = byte; // GB-Link merge: diagnostic (to be removed)
	++wire->sentUnits;
	if (wire->sentUnits <= TRACE_UNITS) {
		_trace(wire, "unit out #%u %02X (phase %d, debt %u)", wire->sentUnits, byte, wire->phase, wire->readDebt);
	}
	return true;
}

static void _countFlush(void* context) {
	struct UDSWire* wire = context;
	wire->inner.flush(wire->inner.context);
}

static bool _countPop(void* context, uint8_t* byte) {
	struct UDSWire* wire = context;
	if (!wire->inner.pop(wire->inner.context, byte)) {
		return false;
	}
	s_capIn[wire->recvUnits % CAP_UNITS] = *byte; // GB-Link merge: diagnostic (to be removed)
	++wire->recvUnits;
	if (wire->recvUnits <= TRACE_UNITS) { // GB-Link merge: diagnostic (to be removed)
		_trace(wire, "unit in #%u %02X (phase %d, debt %u)", wire->recvUnits, *byte, wire->phase, wire->readDebt);
	}
	if (wire->rnWatch && *byte == 0xFD) {
		// GB-Link merge: the 3DS's first fd after a master's sync, wherever it is read (the sync's tail, a debt, a block): the start of
		// its random-number list, T (see _rnMaster)
		wire->rnWatch = false;
		wire->rnFirstSeen = true;
		wire->rnFirst = wire->recvUnits - 1;
	}
	return true;
}

static bool _countPeek(void* context, uint8_t* byte) {
	struct UDSWire* wire = context;
	return wire->inner.peek(wire->inner.context, byte);
}

static size_t _countWaiting(void* context) {
	struct UDSWire* wire = context;
	return wire->inner.waiting(wire->inner.context);
}

static void _countTrace(void* context, const char* line) {
	struct UDSWire* wire = context;
	wire->inner.trace(wire->inner.context, line);
}

void udsWireInit(struct UDSWire* wire, const struct UDSUnitPort* port) {
	memset(wire, 0, sizeof(*wire));
	wire->inner = *port;
	udsCableInit(&wire->cable, &(struct UDSUnitPort) {
		.context = wire,
		.ready = _countReady,
		.queue = _countQueue,
		.flush = _countFlush,
		.pop = _countPop,
		.peek = _countPeek,
		.waiting = _countWaiting,
		.trace = port->trace ? _countTrace : NULL,
	});
	wire->phase = UDS_WIRE_DOWN;
	wire->hostNybble = -1;
	wire->menuHost = 0xD0;
	wire->syncHigh = 0x60;
}

void udsWireSetGeneration(struct UDSWire* wire, int generation) {
	wire->gen2 = generation == 2;
	wire->genDetect = generation == 0;
}

int udsWireGeneration(const struct UDSWire* wire) {
	return wire->genDetect ? 0 : wire->gen2 ? 2 : 1;
}

void udsWireSetFamily(struct UDSWire* wire, int family) {
	wire->family = (uint8_t) family;
}

// The generation from the cartridge's first sync (see udsWireSetGeneration). A 6x with another nybble (a sync seen first after the
// room was entered, as when the board started midway) does not tell: the next one may.
static void _detectGeneration(struct UDSWire* wire, uint8_t byte) {
	const uint8_t high = byte & 0xF0;
	const uint8_t nybble = byte & 0x0F;
	if (high == 0x70 || high == 0x80 || (high == 0x60 && nybble == 1)) {
		wire->gen2 = true;
	} else if (high == 0x60 && nybble == 0) {
		wire->gen2 = false;
	} else {
		_trace(wire, "generation: the cartridge's sync %02X does not tell it yet", byte);
		return;
	}
	wire->genDetect = false;
	_trace(wire, "generation: the cartridge's first sync is %02X: Gen %d", byte, wire->gen2 ? 2 : 1);
}

void udsWireSetCartEcho(struct UDSWire* wire, bool enabled) {
	wire->cartEcho = enabled;
}

// GB-Link merge
void udsWireSetMaster(struct UDSWire* wire, bool master) {
	wire->master = master;
	// After a sync a master's random-number list may come at once, and the 3DS's game copies it from one unit before its own list's
	// start, skipping fd but, in Gen 2, not 00 (see _rnMaster): the zero bytes the 3DS ignores in every sync's last loop go as fd.
	wire->cable.syncZero = master ? 0xFD : 0x00;
	wire->rnWatch = false;
}

static void _menuEnd(struct UDSWire* wire, uint32_t nowMs) { // GB-Link merge: nowMs
	if (wire->pendingZero) {
		// Not the next cycle's stale byte after all: the transfer the cartridge makes once the choice is settled.
		_sendOwed(wire, 0x00);
		wire->pendingZero = false;
	}
	wire->echoWanted = true; // decided when the debt is paid: only then is it known what the 3DS pressed
	wire->menuEndMs = nowMs; // GB-Link merge
	wire->phase = UDS_WIRE_IDLE;
	wire->strandedPending = false;
	wire->idleZeroSent = true;
	wire->outstanding = false;
	wire->preloadHost = false;
}

static void _armEcho(struct UDSWire* wire, uint32_t nowMs) {
	wire->echoWanted = false;
	wire->menuEra = false;
	if (wire->hostPress && !wire->cartPress) {
		// The 3DS chose first and the cartridge took its choice. The 3DS's menu loop goes on until a D0-class byte reaches
		// its kept replies, so answer its further units with the choice (uds-cable's echo).
		wire->cable.echoActive = true;
		wire->cable.echoByte = wire->menuHost;
		wire->cable.echoStartMs = wire->cable.echoLastMs = nowMs;
		wire->cable.echoCount = 0;
	} else if (wire->cartEcho && wire->cartPress && !wire->hostPress) {
		// The cartridge chose first and left; the 3DS has not shown that it took the choice (a 3DS that adopts it sends it back,
		// which would have set hostPress). See udsWireSetCartEcho.
		wire->cable.echoActive = true;
		wire->cable.echoByte = wire->menuCart;
		wire->cable.echoStartMs = wire->cable.echoLastMs = nowMs;
		wire->cable.echoCount = 0;
		_trace(wire, "menu: the cartridge chose %02X first; echoing it to the 3DS", wire->menuCart);
	}
}

static void _enterMenu(struct UDSWire* wire); // GB-Link merge
static void _menuByte(struct UDSWire* wire, uint8_t byte);
static void _battleTurnOver(struct UDSWire* wire); // GB-Link merge

void udsWirePoll(struct UDSWire* wire, uint32_t nowMs) {
	struct UDSUnitPort* port = &wire->cable.port;
	_capPoll(wire, nowMs); // GB-Link merge: diagnostic (to be removed)
	bool ready = port->ready(port->context);

	if (!ready) {
		// The 3DS went away: the cartridge sees an idle line until the session is back.
		if (wire->phase != UDS_WIRE_DOWN || wire->begun) {
			udsCableLost(&wire->cable);
		}
		wire->phase = UDS_WIRE_DOWN;
		wire->begun = false;
		wire->outstanding = false;
		wire->readDebt = 0;
		wire->echoWanted = false;
		wire->battle = false; // GB-Link merge
		return;
	}
	if (wire->phase == UDS_WIRE_DOWN) {
		if (!wire->begun) {
			udsCableBegin(&wire->cable);
			wire->sentUnits = wire->recvUnits = 0; // a new session: both streams count from their first unit
			wire->begun = true;
			wire->readDebt = 0;
			wire->phase = UDS_WIRE_ROLE;
		}
		return; // DOWN with the session up and begun: a sync that timed out; the line stays idle until the session restarts
	}

	uint8_t unused;
	udsCablePoll(&wire->cable, nowMs, &unused); // drops the 3DS's first unit, runs the echo and flushes what is queued
	_payDebt(wire);
	if (wire->echoWanted && wire->readDebt == 0) {
		_armEcho(wire, nowMs);
	} else if (wire->echoWanted && nowMs - wire->menuEndMs > UDS_CABLE_ECHO_QUIET_MS) {
		// GB-Link merge: the 3DS's units that pair with the cartridge's last menu units have not come: its game left the menu
		// before ours did, and the next units it sends are a new phase's (at the table, a sync and the blocks), which an echo
		// would answer with the menu choice. Those units still pay the debt, so both streams stay paired.
		wire->echoWanted = false;
		wire->menuEra = false;
		_trace(wire, "menu: the 3DS left its menu %u units behind; no echo", wire->readDebt);
	}
	if (wire->phase == UDS_WIRE_PASS) {
		_drain(wire);
	}

	if (wire->phase == UDS_WIRE_SYNC && !wire->syncDone) {
		if (wire->readDebt) {
			return; // the 3DS's older units are not this sync's
		}
		int result = 0;
		enum UDSCableStatus status = udsCableSync(&wire->cable, wire->cartNybble, nowMs, &result);
		if (wire->cable.syncNybble >= 0) {
			wire->hostNybble = wire->cable.syncNybble;
		}
		if (status == UDS_CABLE_DONE) {
			wire->syncDone = true;
			if (wire->battle && wire->syncPart != UDS_WIRE_SYNC_LOOPS12) {
				_battleTurnOver(wire); // GB-Link merge: the cartridge's side was over first (see _battleSyncByte)
			}
			if (wire->heldMenu) {
				const uint8_t held = wire->heldMenu; // GB-Link merge (see _syncByte)
				wire->heldMenu = 0;
				_trace(wire, "menu: the cartridge's %02X, kept while the 3DS's side of the sync finished, goes now", held);
				_enterMenu(wire);
				_menuByte(wire, held);
			}
		} else if (status == UDS_CABLE_TIMED_OUT) {
			// Nobody answered: let the cartridge see an idle line, as its own timeout would end the sync.
			wire->phase = UDS_WIRE_DOWN;
			wire->outstanding = false;
		}
	} else if (wire->phase == UDS_WIRE_MENU && nowMs - wire->lastExchangeMs > UDS_WIRE_GAP_MS) {
		_menuEnd(wire, nowMs); // GB-Link merge: nowMs
	} else if (wire->phase == UDS_WIRE_PASS && nowMs - wire->lastExchangeMs > UDS_WIRE_GAP_MS) {
		if (wire->master && wire->recvUnits > wire->sentUnits) {
			// GB-Link merge: units of the 3DS's that have no unit of ours: a block of its waits for every one of them before its game
			// goes on (a mail exchange left short stalls both games), and a cartridge that clocks itself has no exchange left to send
			// them with. Stand-ins go out for them.
			const unsigned owed = wire->recvUnits - wire->sentUnits;
			for (unsigned i = 0; i < owed; ++i) {
				port->queue(port->context, 0x00);
			}
			port->flush(port->context);
			_trace(wire, "pass: %u units the 3DS was owed sent as stand-ins", owed);
		} else if (wire->master && wire->sentUnits + 1 > wire->recvUnits) {
			// GB-Link merge: the other way round, units of ours whose partners have not come yet (frames of the 3DS's lost on the air
			// and sent again). They belong to this phase, and are dropped as they arrive: read by the next sync, they would put it
			// that many units behind the 3DS for good, and an answer of the 3DS's to an earlier sync would be taken for this one's.
			// (Both counts start after our first unit and with the 3DS's, so the streams are level at one more received than sent.)
			const unsigned late = wire->sentUnits + 1 - wire->recvUnits;
			wire->readDebt += late;
			_trace(wire, "pass: %u units of the 3DS's for it still to come; dropped as they arrive", late);
		} else if (wire->battle && wire->recvUnits + UDS_WIRE_BATTLE_TAIL > wire->sentUnits) {
			// GB-Link merge: a battle's clock reads the cartridge only once the battle's opening is over (uds_battle.h), but the 3DS's
			// game exchanges twice more after its patch lists, the second time only once a unit of ours has come for it, and takes
			// whatever unit comes as their partner: with the cartridge's first action there, the 3DS leaves the battle. A cable's
			// cartridge answers them with the last byte of its block, 00, again. Stand-ins do that: the first of the two is in by now,
			// and they go one unit past the second, where our stream stood before the block.
			const unsigned owed = wire->recvUnits + UDS_WIRE_BATTLE_TAIL - wire->sentUnits;
			for (unsigned i = 0; i < owed; ++i) {
				port->queue(port->context, 0x00);
			}
			port->flush(port->context);
			_trace(wire, "battle: %u stand-ins for the 3DS's exchanges after its blocks", owed);
		}
		wire->phase = UDS_WIRE_IDLE;
		wire->mailMode = false;
		// GB-Link merge: not in a battle, whose clock reads the cartridge only once the battle's opening is over (uds_battle.h): the
		// stand-ins above go in place of its last byte of the blocks, and the first byte read is the cartridge's first action, which
		// starts that turn's sync.
		wire->strandedPending = !wire->battle;
		wire->outstanding = false;
		wire->preloadHost = false;
		wire->blockStoring = false;
		wire->rxHead = wire->rxCount = 0; // what was read for the cartridge and not delivered belongs to this phase
	}
}

// GB-Link merge: the zero bytes of a sync's third loop as the cartridge sends them. A master's first one goes out a transfer late (its
// rSB is loaded at the end of the transfer before), so its tenth goes with whatever it clocks next. After a CANCEL on both sides a
// Gen 2 game runs ExitLinkCommunications (pokecrystal engine/link/link.asm), a transfer of its own clock that carries that tenth
// and leaves 00 in rSB: the first transfer of the table's sync, when its player sits again, carries an eleventh, which is still this
// sync's and not a raw exchange.
static unsigned _loop3Zeros(const struct UDSWire* wire) {
	const bool exits = wire->master && wire->gen2 && wire->cartNybble == 0x0F && wire->hostNybble == 0x0F;
	return exits ? UDS_WIRE_LOOP3_ZEROS + 1 : UDS_WIRE_LOOP3_ZEROS;
}

uint8_t udsWirePreload(struct UDSWire* wire) {
	uint8_t host;
	wire->preloadHost = false;
	wire->preloadFill = false;
	switch (wire->phase) {
	case UDS_WIRE_DOWN:
		return UDS_WIRE_IDLE_LINE;
	case UDS_WIRE_ROLE:
		return UDS_WIRE_ROLE_SLAVE;
	case UDS_WIRE_IDLE:
		return wire->idleZeroSent ? UDS_WIRE_NO_DATA : 0x00;
	case UDS_WIRE_SYNC:
		// Nothing until the 3DS's nybble is known (the cartridge's first loop runs until it receives a 6x); then what a slave
		// that had synced with that nybble would answer: 60|nybble through the first two loops, 00 through the third.
		if (wire->hostNybble < 0) {
			return UDS_WIRE_NO_DATA;
		}
		switch (wire->syncPart) {
		case UDS_WIRE_SYNC_LOOPS12:
			return wire->syncHigh | wire->hostNybble;
		case UDS_WIRE_SYNC_LOOP3:
			return wire->zeros < _loop3Zeros(wire) ? 0x00 : UDS_WIRE_NO_DATA;
		case UDS_WIRE_SYNC_DONE:
			// Both sides are finished: what comes next is an ordinary exchange, so answer it as one.
			if (wire->syncDone && _hostUnit(wire, &host)) {
				wire->preloadHost = true;
				return host;
			}
			return UDS_WIRE_NO_DATA;
		}
		return UDS_WIRE_NO_DATA;
	case UDS_WIRE_MENU:
		// Gen 1's menu loops until someone presses A, so an assumed D0 does no harm there. Gen 2's Link_EnsureSync is a rendezvous that
		// returns as soon as a reply is in the D range: an assumed D0 ended it before the 3DS's game had reached its own menu (a Gen 1 game
		// in a Time Capsule trade), the Gen 2 game walked on and the 3DS waited at its menu for ever. Until a selection of the 3DS's has been
		// read the cartridge is told it has no data and goes on asking, as on a cable with no partner.
		// GB-Link merge: a cartridge the board clocks is told 00 instead, as the 3DS's game in its sync's last loop would: an FE has
		// Serial_ExchangeByte send the same byte again, and the third byte of a Serial_ExchangeSyncBytes cycle is 00
		// (wLinkPlayerSyncBuffer + 2, never written), which the menu holds. A cartridge an FE caught there sent nothing else, and
		// the 3DS's game, a master that sends its next unit only once ours has come, waited for ever. A 00 lets the cycle go on,
		// and every one of its Dx goes out.
		if (wire->gen2 && !wire->menuHostKnown) {
			return wire->master ? UDS_WIRE_NO_DATA : 0x00;
		}
		return wire->menuHost;
	case UDS_WIRE_PASS:
		_drain(wire); // a block cannot wait for the next poll
		while (wire->blockSkip && wire->rxCount) {
			_rxTake(wire); // the partner of an FE that was stored as data: dropped so that the block does not shift
			--wire->blockSkip;
		}
		while (wire->mailMode && !wire->mailPre && wire->rxCount && wire->rx[wire->rxHead] != _mailRun(wire)) {
			_rxTake(wire); // what is left of the 3DS's patch block ahead of its mail: not part of the mail, which begins with its $20 run
		}
		if (!wire->rxCount) {
			if (wire->mailMode) {
				// The mail block's replies are all stored, and its first reply, whatever it is, ends the ignoring: an FE would be stored as
				// data like any other. The receiver finds the partner's mail by scanning for the first $20 and skipping
				// the whole run of $20 and FE, so a run of any length is harmless: until the first byte of real mail data is served, late
				// replies are $20 and the real units are kept and served in order (nothing is lost at the head, where the first message
				// is; the tail is cut by as many replies as were late, which is the padding of the patch set). After that a missing reply
				// is a 00 and the real unit is dropped when it arrives, so what follows stays aligned.
				wire->preloadFill = true;
				return wire->mailData ? 0x00 : _mailRun(wire);
			}
			if (wire->blockStoring && (wire->blockRemaining == 1 ||
			    (wire->blockIndex % UDS_WIRE_BLOCKS != 0 && wire->blockRemaining <= UDS_WIRE_BURST_SLACK))) { // GB-Link merge: the slack
				// The last byte the cartridge stores is the first unit of the next block (the 3DS's player block is one unit short of what
				// the cartridge stores), which the 3DS produces only after it has received our block. Stand in for it with what it will be;
				// the real unit is dropped when it arrives.
				wire->preloadFill = true;
				return wire->blockIndex % UDS_WIRE_BLOCKS == 1 ? 0xFD : 0x00;
			}
			return UDS_WIRE_NO_DATA;
		}
		host = wire->rx[wire->rxHead];
		// GB-Link merge: not a master's random-number list, which player 1 does not use, and which the 3DS paces by our units: held
		// while the padding waits for the cartridge's own list (_rnMaster), both would wait for ever.
		if (!wire->blockStoring && !wire->mailMode && host == 0xFD && !(wire->master && wire->blockIndex % UDS_WIRE_BLOCKS == 0)) {
			// The cartridge is ignoring replies until an fd; once it has one it stores what follows, and a reply that is not there
			// is stored as FE. Hold the fd (the cartridge ignores FE and goes on sending fd) until the whole block is in the buffer,
			// so that every byte after it can be served.
			unsigned need = _blockSize(wire);
			if (wire->blockIndex % UDS_WIRE_BLOCKS != 0) {
				need -= UDS_WIRE_BURST_SLACK; // GB-Link merge
			}
			if (wire->rxCount < need) {
				return UDS_WIRE_NO_DATA;
			}
		}
		wire->preloadHost = true;
		return host;
	}
	return UDS_WIRE_IDLE_LINE;
}

// One unit per completed exchange. If the reply was a unit from the 3DS the exchange is complete: consume it and send the
// master's byte. If it was our FE nothing completed: the master will re-send the same byte, so its unit is sent once, now (the 3DS
// must see it to produce its own), and not again on the retry.
static void _blockStored(struct UDSWire* wire) {
	if (wire->blockRemaining && --wire->blockRemaining == 0) {
		_trace(wire, "block %u done (%u replies were FE inside it)", wire->blockIndex, wire->blockUnderruns);
		wire->blockStoring = false;
		wire->blockSkip += wire->blockLate; // GB-Link merge: the units the window did not reach, the end of the 3DS's block
		wire->blockLate = 0;
		++wire->blockIndex;
		if (wire->blockIndex % UDS_WIRE_BLOCKS == 0) {
			s_capDue = true; // GB-Link merge: diagnostic (to be removed)
			s_capDueMs = 0;
		}
		wire->blockUnderruns = 0;
		if (wire->blockIndex % UDS_WIRE_BLOCKS == 1) {
			wire->rnCovered = false; // the list of the next cycle is covered afresh
		}
		if (!wire->master && wire->gen2 && wire->blockIndex % UDS_WIRE_BLOCKS == 0 && wire->syncHigh == 0x80) {
			// GB-Link merge: a Colosseum's patch lists (its syncs are SERIAL_BATTLE's, 8x) were its last block: its battle starts
			wire->battle = true;
		}
		if (wire->gen2 && wire->blockIndex % UDS_WIRE_BLOCKS == 0) {
			wire->mailData = wire->mailPre = false;
			wire->mailLead = false; // GB-Link merge
				wire->mailMode = true; // the patch lists were the third block; in the Trade Center a fourth follows
		}
	}
}

// Stream positions. Both streams count from their first unit (the 3DS's EF and our first unit are both index -2001), and unit k of
// ours is paired with unit k of the 3DS's: sentUnits is the position our next unit takes, and the unit at the head of the receive
// buffer is the 3DS's unit number recvUnits - rxCount.
static unsigned _headPosition(const struct UDSWire* wire) {
	return wire->recvUnits - wire->rxCount;
}

// While the cartridge waits for a block it sends fd, and they go out only as padding the 3DS needs: never more than one unit ahead
// of what the 3DS has delivered (its exchanges are paced by ours; it never waits on one we have not sent), and once the 3DS's own
// block can be seen in the buffer, never past the position our block must start at (see _alignBlock).
static bool _padAllowed(const struct UDSWire* wire) {
	if (wire->sentUnits > wire->recvUnits) {
		return false;
	}
	if (wire->rnCovered && wire->blockIndex % UDS_WIRE_BLOCKS == 0) {
		// The 3DS's list is under way (it runs ahead of ours), and its player block comes after the list's last position: stop there.
		if (wire->master && wire->rnSuppress && !wire->rnNumbers) {
			return wire->sentUnits < wire->rnTarget; // GB-Link merge: a master's list goes there (_rnMaster)
		}
		return wire->sentUnits < wire->rnListEnd;
	}
	if (wire->blockIndex % UDS_WIRE_BLOCKS != 0 && !wire->blockStoring && !wire->mailMode) {
		unsigned i;
		for (i = 0; i < wire->rxCount; ++i) {
			if (wire->rx[(wire->rxHead + i) % UDS_WIRE_RX] == 0xFD) {
				return wire->sentUnits + 1 < _headPosition(wire) + i;
			}
		}
	}
	return true;
}

// The cartridge's ignoring has just ended on the 3DS's first preamble fd of a block (player block or patch lists), at position T.
// The 3DS's block is preamble fd, then data: the player block 6 fd, 441 bytes (name, party, IDs, structs, OT names, nicknames) and 3 of
// padding, 450 in all; the patch lists 3 fd and 197. Its exchanges receive one unit behind what they send, so it stores our units T-1
// to T+448 (measured: with our block 11 late the nickname of the sixth Pokemon kept exactly two letters, the last two our window left
// it), skips the fd and copies 441 bytes from the first other one. The cartridge's block (the same layout) must therefore start at
// T-1, as the 3DS's own did in its stream: what we have sent up to here is padding, so fill up to T-1 with fd, or, if we are already
// past it, leave out as many of the cartridge's own preamble fd as that.
//
// The player block is placed by its data instead (the trainer name, the first byte that is not fd), because that is what the 3DS's
// unpacking finds. T is the position of the 3DS's first preamble fd; its own name is at T+6. Gen 2 stores 450 units of ours from T-1
// and searches from the window's first byte [measured]: our name at T+6 (where the nickname fix put it, live with Azahar) has all 441
// bytes inside, two to spare. Gen 1's window is not measured; the name goes at T+6 too, which needs its start at T+3 or before (its
// unpacking, cable_club.asm, skips the window's first three bytes) and at T-3 or after (415 bytes of data in 424).
//
// The cartridge's own random-number list is not sent (rnSuppress, counted to ten numbers) and must be over here: its bytes lag one
// exchange on the wire, so its tenth number can be the stale byte of the exchange that ends the ignoring. That exchange is not counted,
// and a live Gen 1 trade had the count end on the trainer name's first letter instead, which went out as fd: the 3DS read the whole
// party one byte late (a traded Rapidash arrived as a Nidoking, the next species in the list, with its struct and names shifted).
// The cartridge's first byte after its ignoring ends is sent as fd whatever it is, for the same reason.
static void _alignBlock(struct UDSWire* wire) {
	struct UDSUnitPort* port = &wire->cable.port;
	unsigned t = _headPosition(wire) - 1; // the unit just taken
	if (wire->blockIndex % UDS_WIRE_BLOCKS == 1) {
		wire->dataTarget = t + (wire->gen2 ? UDS_WIRE_DATA_AT_GEN2 : UDS_WIRE_DATA_AT_GEN1);
		wire->dataAligning = true;
		wire->dataFirst = true;
		wire->rnSuppress = false; // the cartridge's list is over (see above)
		wire->blockDrop = 0;
		s_capT1 = t; // GB-Link merge: diagnostic (to be removed)
		s_capData = wire->dataTarget;
		_trace(wire, "block %u: the 3DS's starts at unit %u; our data will start at %u", wire->blockIndex, t, wire->dataTarget);
		return;
	}
	unsigned target = t ? t - 1 : 0;
	if (wire->blockIndex % UDS_WIRE_BLOCKS == 2) {
		s_capT2 = t; // GB-Link merge: diagnostic (to be removed)
	}
	unsigned preamble = wire->blockIndex % UDS_WIRE_BLOCKS == 1 ? UDS_WIRE_PREAMBLE : UDS_WIRE_PATCH_PREAMBLE;
	if (wire->sentUnits <= target) {
		unsigned fill = target - wire->sentUnits;
		unsigned i;
		for (i = 0; i < fill; ++i) {
			port->queue(port->context, 0xFD);
		}
		wire->blockDrop = 0;
		_trace(wire, "block %u: the 3DS's starts at unit %u; ours starts at %u after %u fd of padding", wire->blockIndex, t, target, fill);
	} else {
		unsigned late = wire->sentUnits - target;
		wire->blockDrop = late < preamble ? late : preamble;
		_trace(wire, "block %u: the 3DS's starts at unit %u; ours would start %u late, leaving out %u of its preamble fd%s", wire->blockIndex, t, late,
		       wire->blockDrop, late > preamble ? " (STILL LATE: the end of the block is lost)" : "");
	}
}

// GB-Link merge: a cartridge that clocks the link itself is player 1, and its random-number list is the one both games use. The 3DS's
// game copies it from the 17 units of ours it stores from T-1 (T: its list's first fd), skipping what is in front of the numbers: fd
// and fe, and 00 in Gen 1 only (pokered CableClub_DoBattleOrTradeAgain, pokecrystal Link_CopyRandomNumbers). Up to the cartridge's
// numbers everything therefore goes out as fd, the zero bytes player 1 sends ahead of its list included, and the padding
// stops at T+UDS_WIRE_RN_AT; the numbers go from there, which leaves the window three units to spare at each end. The cartridge's
// bytes lag one exchange (see _alignBlock): its numbers are the ten after its fd, the last in the exchange after its window.
static void _rnMaster(struct UDSWire* wire, uint8_t byte, bool retry) {
	struct UDSUnitPort* port = &wire->cable.port;
	if (wire->rnSuppress && wire->rnSeenFd && byte != 0xFD) {
		if (!wire->rnNumbers) {
			unsigned fill = 0;
			while (wire->sentUnits < wire->rnTarget && fill < UDS_WIRE_RX) {
				port->queue(port->context, 0xFD);
				++fill;
			}
			const unsigned t = wire->rnTarget - UDS_WIRE_RN_AT;
			_trace(wire, "block 0: the cartridge's list goes from unit %u, the 3DS's started at %u%s", wire->sentUnits, t,
			       wire->sentUnits > t + 2 * UDS_WIRE_RN_AT ? " (STILL LATE: the 3DS's game does not get the whole list)" : "");
		}
		port->queue(port->context, byte);
		if (++wire->rnNumbers >= UDS_WIRE_RN_NUMBERS) {
			wire->rnSuppress = false;
		}
		return;
	}
	if (byte == 0xFD || wire->rnCovered) {
		if (byte == 0xFD && wire->rnSuppress) {
			wire->rnSeenFd = true;
		}
		if (_padAllowed(wire)) {
			port->queue(port->context, 0xFD);
		}
	} else if (!retry) {
		// A real exchange ahead of the 3DS's list, sent once: a zero byte as fd (player 1's ahead of its list), anything else as it
		// is (Gen 2's room confirm, Link_EnsureSync, is a raw exchange too).
		port->queue(port->context, byte ? byte : 0xFD);
		++wire->pending;
	}
}

// Units are index-paired with the 3DS's: our unit k is what the 3DS receives in its exchange k, so a block we send must begin at
// the index where the 3DS's own block begins, or its ignoring phase ends too early and it stores the wrong bytes (padding fds 25
// positions ahead of its block put our random numbers where its player block started, and the trade menu showed garbage).
// While the cartridge only waits (before a block's data) the exchanges therefore run in lockstep with the 3DS's units: a retry
// after FE is not a new exchange and sends nothing, and the fd it repeats goes out only as the reply to the previous one arrives.
// Any other byte is real data (the tail of the previous block, stale bytes) and always goes. Inside a block's data every exchange
// sends.
static void _pass(struct UDSWire* wire, uint32_t nowMs, uint8_t byte) {
	(void) nowMs;
	struct UDSUnitPort* port = &wire->cable.port;
	bool storing = wire->blockStoring;
	bool opening = false;
	bool answered = false;
	// (Not in the mail block: there an FE is stored, so every exchange is a real one and sends its unit.)
	bool retry = !wire->mailMode && wire->outstanding && wire->outstandingByte == byte && !wire->preloadHost && !wire->preloadFill;
	if (wire->preloadHost && wire->rxCount) {
		uint8_t host = _rxTake(wire);
		answered = true;
		if (wire->mailMode) {
			if (host == _mailRun(wire)) {
				wire->mailPre = true;
			} else if (wire->mailPre) {
				wire->mailData = true; // the first byte of mail data after the run
			}
		}
		if (storing) {
			_blockStored(wire);
		} else if (host == 0xFD && !wire->mailMode) {
			// This fd ends the cartridge's ignoring: the replies after it are the block.
			opening = true;
			wire->blockStoring = true;
			wire->blockRemaining = _blockSize(wire);
			wire->blockUnderruns = 0;
			wire->pending = 0;
			_trace(wire, "block %u opens, %u units buffered", wire->blockIndex, wire->rxCount);
			if (wire->master && wire->blockIndex % UDS_WIRE_BLOCKS == 0 && !wire->rnCovered) {
				// GB-Link merge: not held (see _preload), the 3DS's first fd can be served as soon as it is in: it was at T.
				const unsigned t = wire->rnFirstSeen ? wire->rnFirst : _headPosition(wire) - 1;
				wire->rnCovered = true;
				wire->rnListEnd = t + UDS_WIRE_RN_POSITIONS - 1;
				wire->rnTarget = t + UDS_WIRE_RN_AT;
				wire->rnSuppress = true;
				wire->rnSeenFd = false;
				wire->rnNumbers = 0;
				s_capFrom = t; // GB-Link merge: diagnostic (to be removed)
				_trace(wire, "block %u: the 3DS's list started at unit %u (units: %u received, %u sent)", wire->blockIndex, t,
				       wire->recvUnits, wire->sentUnits);
			}
		}
	} else if (wire->preloadFill) {
		if (!wire->mailMode || wire->mailData) {
			++wire->blockSkip; // the real unit that this stood in for
		} // (ahead of the mail data nothing is dropped: the real stream is served whole after the $20 run, see _preload)
		if (storing) {
			_trace(wire, "block %u: the last byte was not there yet, filled in", wire->blockIndex);
		}
		_blockStored(wire);
	} else if (storing) {
		// No unit in the buffer inside the data: the cartridge stores an FE. The block is damaged by that one byte; the 3DS's
		// next unit is dropped so that the rest does not shift.
		// GB-Link merge: not inside a block for a cartridge that clocks itself, whose reply can miss its exchange with the unit
		// there. The games skip every FE when they copy a received block (pokecrystal Link_CopyOTData, the patch and random-number
		// loops), so the unit is served at the next exchange and the block stays whole; the units the window then does not reach
		// (the end of the 3DS's block, its padding) are dropped once it is over (_blockStored).
		++wire->blockUnderruns;
		if (!wire->master || wire->blockIndex % UDS_WIRE_BLOCKS == 0) {
			++wire->blockSkip; // (a master's block 0 too: player 1 does not use the 3DS's list, and its fd must not reach the next block)
		} else {
			++wire->blockLate;
		}
		_blockStored(wire);
	} else if (wire->master && wire->mailMode && wire->mailData) {
		// GB-Link merge: a reply that missed its exchange inside the mail data, which the game copies as it is: the FE stands in
		// for the unit, dropped when it is served, as a missing one is above.
		++wire->blockSkip;
	}
	if (!storing && !wire->mailMode && !wire->rnCovered && wire->blockIndex % UDS_WIRE_BLOCKS == 0 && wire->rxCount && wire->rx[wire->rxHead] == 0xFD) {
		// The 3DS's random-number list is starting (its first fd is next in line). The list is of no consequence (the hook wrapper's
		// trades leave the 3DS's all fd), so the cartridge's own units for it are not sent: fd stand in for them, as many as the 3DS
		// needs to go on (see _padAllowed), so that the stream stays level with the 3DS's for the player block that follows.
		wire->rnCovered = true;
		s_capFrom = _headPosition(wire); // GB-Link merge: diagnostic (to be removed)
		wire->rnListEnd = _headPosition(wire) + UDS_WIRE_RN_POSITIONS - 1; // its 7 fd and 10 numbers
		wire->rnSuppress = true;
		wire->rnSeenFd = false;
		wire->rnNumbers = 0;
		wire->rnTarget = (wire->master && wire->rnFirstSeen ? wire->rnFirst : _headPosition(wire)) + UDS_WIRE_RN_AT; // GB-Link merge
		_trace(wire, "block %u: the 3DS's list starts (units: %u received, %u sent); dropping the cartridge's own", wire->blockIndex, wire->recvUnits, wire->sentUnits);
	}
	if (opening && wire->blockIndex % UDS_WIRE_BLOCKS != 0) {
		if (wire->master && wire->rnSuppress) {
			_rnMaster(wire, byte, retry); // GB-Link merge: a master's tenth number comes with the exchange that ends this ignoring
		}
		_alignBlock(wire); // the cartridge's ignoring fd: the units in front of its block are decided there
	} else if (wire->master && !wire->mailMode && (wire->rnSuppress || wire->blockIndex % UDS_WIRE_BLOCKS == 0)) {
		_rnMaster(wire, byte, retry); // GB-Link merge
	} else if (wire->rnSuppress) {
		// The cartridge's own list (fd preamble, then ten numbers, all below fd) is not sent.
		if (byte == 0xFD) {
			wire->rnSeenFd = true;
		} else if (wire->rnSeenFd && ++wire->rnNumbers >= UDS_WIRE_RN_NUMBERS) {
			wire->rnSuppress = false;
		}
		if (_padAllowed(wire)) {
			port->queue(port->context, 0xFD);
		}
	} else if (storing && wire->dataAligning) {
		// The player block's preamble: fd up to the data's place, then the data from there (see _alignBlock).
		uint8_t sent = wire->dataFirst ? 0xFD : byte;
		wire->dataFirst = false;
		if (sent == 0xFD) {
			if (wire->sentUnits < wire->dataTarget) {
				port->queue(port->context, 0xFD);
			}
		} else {
			unsigned fill = 0;
			while (wire->sentUnits < wire->dataTarget && fill < UDS_WIRE_RX) {
				port->queue(port->context, 0xFD);
				++fill;
			}
			if (wire->sentUnits > wire->dataTarget) {
				_trace(wire, "block %u: our data starts %u units late (STILL LATE: the end of the block is lost)", wire->blockIndex,
				       wire->sentUnits - wire->dataTarget);
			} else {
				_trace(wire, "block %u: our data starts at unit %u", wire->blockIndex, wire->sentUnits);
			}
			port->queue(port->context, sent);
			wire->dataAligning = false;
		}
	} else if (storing && wire->blockDrop && byte == 0xFD) {
		--wire->blockDrop; // a preamble fd of a block that would otherwise start late (see _alignBlock)
	} else if (storing || wire->mailMode) {
		if (wire->master && wire->mailMode && !wire->mailLead && byte == _mailRun(wire)) {
			// GB-Link merge: the 3DS stores our mail from one unit before its own $20 run, which comes after its leftovers, and
			// its mail goes on only once it has a unit of ours for each of its own. A cartridge that clocks itself starts its mail
			// as soon as its patch lists are over: $20 stand-ins in front of its run make up the difference, so that the 3DS's
			// window opens inside one unbroken run whatever the exact count, and both streams stay level.
			for (unsigned i = 0; i < UDS_WIRE_MAIL_LEAD; ++i) {
				port->queue(port->context, _mailRun(wire));
			}
			wire->mailLead = true;
			_trace(wire, "mail: %u stand-ins in front of the cartridge's own run", UDS_WIRE_MAIL_LEAD);
		}
		port->queue(port->context, byte);
	} else if (byte == 0xFD) {
		// The cartridge waits for a block, sending fd: they are padding, sent only as the 3DS needs them (see _padAllowed).
		if (_padAllowed(wire)) {
			port->queue(port->context, 0xFD);
		}
	} else if (!retry) {
		port->queue(port->context, byte);
		++wire->pending;
	}
	// The exchange that got FE is retried by the cartridge a frame later with the same byte.
	wire->outstanding = !storing && !opening && !answered && !wire->preloadFill && !wire->mailMode;
	wire->outstandingByte = byte;
	port->flush(port->context);
}

static void _enterPass(struct UDSWire* wire) {
	wire->phase = UDS_WIRE_PASS;
	wire->battle = false; // GB-Link merge
	wire->outstanding = false;
	wire->preloadHost = false;
	wire->blockStoring = false;
	wire->blockIndex = 0;
	wire->blockRemaining = 0;
	wire->blockUnderruns = 0;
	wire->blockSkip = 0;
	wire->blockLate = 0; // GB-Link merge
	wire->blockDrop = 0;
	wire->dataAligning = wire->dataFirst = false;
	wire->mailMode = false;
	wire->mailData = wire->mailPre = false;
	wire->mailLead = false; // GB-Link merge
	wire->rnCovered = wire->rnSuppress = false;
	wire->rxHead = wire->rxCount = 0;
	wire->pending = 0;
}

static void _startSync(struct UDSWire* wire, uint32_t nowMs, uint8_t byte, uint8_t stale) {
	if (wire->genDetect) {
		_detectGeneration(wire, byte);
	}
	wire->phase = UDS_WIRE_SYNC;
	wire->cartNybble = byte & 0x0F;
	wire->syncHigh = byte & 0xF0;
	udsCableSetSyncHigh(&wire->cable, wire->syncHigh);
	if (wire->syncHigh != 0x80) {
		wire->battle = false; // GB-Link merge: a battle's turns are 8x; any other sync is not one
	}
	wire->cable.syncPatient = wire->battle; // GB-Link merge
	wire->hostNybble = -1;
	wire->syncDone = false;
	wire->rnWatch = wire->master; // GB-Link merge
	wire->rnFirstSeen = false;
	wire->heldMenu = 0; // GB-Link merge
	wire->syncPart = UDS_WIRE_SYNC_LOOPS12;
	wire->zeros = 0;
	wire->stale = stale;
	wire->outstanding = false;
	wire->preloadHost = false;
	udsWirePoll(wire, nowMs);
}

static void _enterMenu(struct UDSWire* wire) {
	wire->phase = UDS_WIRE_MENU;
	wire->battle = false; // GB-Link merge
	wire->pendingZero = false;
	wire->hostPress = false;
	wire->cartPress = false;
	wire->menuEra = true;
	wire->echoWanted = false;
	wire->menuHost = 0xD0;
	wire->menuHostKnown = false;
	wire->outstanding = false;
	wire->preloadHost = false;
}

static void _menuByte(struct UDSWire* wire, uint8_t byte) {
	wire->pendingZero = false; // the held 00 was a cycle's stale byte
	if (byte & 0x0C) {
		wire->cartPress = true;
		wire->menuCart = byte;
	}
	if (wire->readDebt >= UDS_WIRE_MENU_AHEAD) {
		_trace(wire, "menu: %02X held, %u units owed", byte, wire->readDebt); // GB-Link merge: diagnostic (to be removed)
		return; // the 3DS is behind: do not run ahead of its units (the send window is small)
	}
	// The cartridge is not shown the 3DS's unit that pairs with this one (it is told the 3DS's selection instead); the unit is
	// read and dropped as it arrives, and the selection it carries is kept.
	_sendOwed(wire, byte);
}

static void _idle(struct UDSWire* wire, uint32_t nowMs, uint8_t byte) {
	if (wire->strandedPending) {
		// The first byte after a quiet PASS is the last one of it, stranded in the serial register by the lag.
		wire->strandedPending = false;
		_sendOwed(wire, byte);
		return;
	}
	wire->idleZeroSent = true;
	if (_isSync(wire, byte)) {
		_startSync(wire, nowMs, byte, wire->lastMaster);
	} else if (_isMenu(byte)) {
		_enterMenu(wire);
		_menuByte(wire, byte);
	} else if (byte != 0x00 && byte != UDS_WIRE_NO_DATA) {
		// Raw exchange. This one got FE, so the cartridge retries it and the retry is the first.
		_enterPass(wire);
	}
}

// GB-Link merge: a Gen 2 battle's turn (_LinkBattleSendReceiveAction): the cartridge sends its action (8x) every frame until it has
// the 3DS's, for ten frames more, then 00 for ten (LinkDataReceived), and goes on with the turn. The 3DS's action is given until the
// cartridge's first 00 (LOOPS12), 00 after it; once the 3DS's side of the sync is over too the turn is, and the line is idle until
// the cartridge's next action starts the next turn's sync. Nothing but those zeros follows a turn's sync, so none of its bytes starts
// a raw exchange (PASS), and the zeros are not counted: the board's battle clock hands on each of the cartridge's bytes once a frame
// at most and can miss one (uds_battle.h). Its next action, while the 3DS's side of this turn is still finishing, waits: it comes
// again every frame.
static void _battleTurnOver(struct UDSWire* wire) {
	wire->phase = UDS_WIRE_IDLE;
	wire->idleZeroSent = true;
	wire->strandedPending = false;
	wire->outstanding = false;
	wire->preloadHost = false;
}

static void _battleSyncByte(struct UDSWire* wire, uint8_t byte) {
	if (wire->syncPart == UDS_WIRE_SYNC_LOOPS12 && byte == 0x00) {
		wire->syncPart = UDS_WIRE_SYNC_LOOP3;
		wire->zeros = 1;
	}
	if (wire->syncPart != UDS_WIRE_SYNC_LOOPS12 && wire->syncDone) {
		_battleTurnOver(wire);
	}
}

static void _syncByte(struct UDSWire* wire, uint32_t nowMs, uint8_t byte) {
	if (wire->battle) {
		_battleSyncByte(wire, byte); // GB-Link merge
		return;
	}
	switch (wire->syncPart) {
	case UDS_WIRE_SYNC_LOOPS12:
		if (byte == 0x00) {
			wire->syncPart = UDS_WIRE_SYNC_LOOP3;
			wire->zeros = 1;
		}
		return;
	case UDS_WIRE_SYNC_LOOP3:
		if (byte == 0x00) {
			if (++wire->zeros >= _loop3Zeros(wire)) {
				wire->syncPart = UDS_WIRE_SYNC_DONE;
			}
		} else if (wire->zeros >= UDS_WIRE_LOOP3_ZEROS) {
			// GB-Link merge: the usual zeros are in and ExitLinkCommunications' 00 has not come (see _loop3Zeros): this byte is what
			// follows the sync, from a master that leaves without it (the page's trade code clocks as a game does, but has no such
			// exchange)
			wire->syncPart = UDS_WIRE_SYNC_DONE;
			_syncByte(wire, nowMs, byte);
		} else if (_isSync(wire, byte)) {
			wire->syncPart = UDS_WIRE_SYNC_LOOPS12;
			wire->zeros = 0;
		}
		return;
	case UDS_WIRE_SYNC_DONE:
		if (!wire->syncDone) {
			if (wire->master && _isSync(wire, byte) && byte != (uint8_t) (wire->syncHigh | wire->cartNybble)) {
				// GB-Link merge: a master has gone on to its next sync (it does not wait) while the 3DS's tail of this one is still being
				// read: the tail ends at the 3DS's next sync, whose units are left for the one the cartridge has started (udsCableSync).
				wire->cable.syncTailStrict = true;
			} else if (wire->master && _isMenu(byte)) {
				// GB-Link merge: so has a master gone on to a menu (Gen 2's room confirm, Link_EnsureSync, after the receptionist's sync).
				// It sends the byte only until the 3DS's reaches it, which can be before this sync is done here: kept, and sent then.
				wire->heldMenu = byte;
			}
			return; // the 3DS side is still finishing; the cartridge keeps getting FE and retrying
		}
		if (_isSync(wire, byte)) {
			_startSync(wire, nowMs, byte, 0x00);
		} else if (_isMenu(byte)) {
			_enterMenu(wire);
			_menuByte(wire, byte);
		} else {
			// Raw exchange from here, which begins with the byte the cartridge's serial register held before the sync. This byte is
			// an exchange like any other (a plain transfer start such as a zero byte is not retried after FE, so it must not be dropped).
			_enterPass(wire);
			_sendOwed(wire, wire->master && !wire->stale ? 0xFD : wire->stale); // GB-Link merge: a master's zero as fd (udsWireSetMaster)
			_pass(wire, nowMs, byte);
		}
		return;
	}
}

// GB-Link merge (see uds-wire.h)
enum UDSWirePeek udsWirePeek(struct UDSWire* wire, uint8_t high, bool answer, uint8_t* unit) {
	// The master's last 00 of a sync goes out with its next exchange (a game's rSB is loaded a transfer ahead), so its third loop
	// counts as over once it has begun
	const bool between = wire->phase == UDS_WIRE_IDLE ||
	    (wire->phase == UDS_WIRE_SYNC && wire->syncDone && wire->syncPart != UDS_WIRE_SYNC_LOOPS12 && !wire->battle);
	if (!between) {
		return UDS_WIRE_PEEK_BUSY;
	}
	_payDebt(wire);
	if (!_hostUnit(wire, unit)) {
		return UDS_WIRE_PEEK_NONE;
	}
	if ((*unit & 0xF0) == high || *unit == 0xFD) {
		return UDS_WIRE_PEEK_LEFT;
	}
	if (!answer) {
		return UDS_WIRE_PEEK_WAITING;
	}
	struct UDSUnitPort* port = &wire->cable.port;
	uint8_t host;
	port->pop(port->context, &host);
	_send(wire, UDS_WIRE_PEEK_ANSWER);
	return UDS_WIRE_PEEK_ANSWERED;
}

// GB-Link merge
void udsWireNoReply(struct UDSWire* wire) {
	wire->preloadHost = false;
	wire->preloadFill = false;
}

// GB-Link merge (see uds-wire.h)
struct UDSWireReply udsWireReply(struct UDSWire* wire) {
	struct UDSWireReply reply;
	reply.byte = udsWirePreload(wire);
	reply.host = wire->preloadHost;
	reply.fill = wire->preloadFill;
	return reply;
}

bool udsWireReplied(struct UDSWire* wire, struct UDSWireReply reply) {
	// The preload reads in what the 3DS has delivered and drops what the replies before this one left over, as before any exchange.
	const struct UDSWireReply now = udsWireReply(wire);
	wire->preloadHost = reply.host;
	wire->preloadFill = reply.fill;
	return now.byte == reply.byte && now.host == reply.host && now.fill == reply.fill;
}

void udsWireCopy(struct UDSWire* to, const struct UDSWire* from, const struct UDSUnitPort* port) {
	memcpy(to, from, sizeof(*to));
	to->inner = *port;
	to->cable.port.context = to;
	to->cable.port.trace = port->trace ? _countTrace : NULL;
}

void udsWireExchanged(struct UDSWire* wire, uint32_t nowMs, uint8_t masterByte) {
	if (wire->phase == UDS_WIRE_DOWN) {
		return;
	}
	wire->lastExchangeMs = nowMs;
	switch (wire->phase) {
	case UDS_WIRE_DOWN:
		return;
	case UDS_WIRE_ROLE:
		if (masterByte == 0x01) {
			wire->phase = UDS_WIRE_IDLE;
			wire->idleZeroSent = false;
			wire->strandedPending = false;
		}
		break;
	case UDS_WIRE_IDLE:
		_idle(wire, nowMs, masterByte);
		break;
	case UDS_WIRE_SYNC:
		_syncByte(wire, nowMs, masterByte);
		break;
	case UDS_WIRE_MENU:
		if (_isMenu(masterByte)) {
			_menuByte(wire, masterByte);
		} else if (masterByte == 0x00) {
			wire->pendingZero = true;
		} else {
			_menuEnd(wire, nowMs); // GB-Link merge: nowMs
			_idle(wire, nowMs, masterByte);
		}
		break;
	case UDS_WIRE_PASS:
		_pass(wire, nowMs, masterByte);
		break;
	}
	wire->lastMaster = masterByte;
}
