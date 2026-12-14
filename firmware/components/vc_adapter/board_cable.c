/* A link cable between two boards (board_cable.h). */
#include "board_cable.h"

#include <stdio.h>
#include <string.h>

#define NO_DATA 0xFE
#define PREAMBLE 0xFD
#define MAIL_PREAMBLE 0x20
#define MAIL_PREAMBLE_KR 0x52 /* the Korean Gold and Silver's (uds-wire.h UDS_WIRE_MAIL_PREAMBLE_KR) */
/* A Game Boy frame is 16.74 ms; a little more, so that two bytes never land in one of the cartridge's frames. */
#define GAP_FRAME_US 18000
#define GAP_BYTE_US 500
/* Outside the blocks, in exchanges of GAP_FRAME_US: the cartridge's unchanged byte goes again this often (some ten units a second,
   where a unit every exchange, some fifty, was more than the air between two boards carried: the units queued up for tens of
   seconds), and the other side's is given for this long after its last unit. A Gen 2 cartridge passes a sync (WaitLinkTransfer),
   then spends 20 frames and a wait of some 0.4 s before the next (CheckLinkTimeout_Gen2: 75, then 76); the other's old 7x, given
   until FRESH after its last repeat, must be gone by then. */
#define HEARTBEAT 5
#define FRESH 10

static const uint8_t kHeader[3] = {'G', 'B', BOARD_CABLE_VERSION};
#define HEADER_LENGTH 8 /* kHeader, the room, then the seed (low byte first) */
/* A cartridge in its room check sends its room byte every few exchanges (its own two, then one more; at times no data, when the
   clock came before it had set the next): this many in a row without it, and it has gone on. */
#define CHECK_GONE 16
/* A predicted run's bytes go to the other board this many at a time (a frame each would be some 2000 frames a second). */
#define FLUSH_EVERY 16
/* A Gen 2 cartridge's sync byte: $70 plus its link action; at the trade menu the action is a party slot, or CANCEL */
#define SYNC_BASE 0x70
#define CANCEL 0x0F
#define LAST_SLOT 5
/* A Gen 2 cartridge's room byte for the Colosseum (CheckBothSelectedSameRoom: $D0 plus wChosenCableClubRoom, LINK_COLOSSEUM - 1) */
#define COLOSSEUM 0xD2
/* A battle (board_cable.h): the other side's byte is given for this long at least before its next. */
#define BATTLE_HOLD_US 35000
/* Diagnostic: the runs traced per cable at most. */
#define TRACE_RUNS_MAX 20000

static void trace(struct BoardCable *cable, const char *line)
{
    if (cable->port.trace) cable->port.trace(cable->port.context, line);
}

void boardCableInit(struct BoardCable *cable, const struct UDSUnitPort *port, uint32_t seed)
{
    memset(cable, 0, sizeof(*cable));
    cable->port = *port;
    cable->seed = seed;
    gen2SyncsReset(&cable->ownSyncs);
    gen2SyncsReset(&cable->otherSyncs);
}

void boardCableSetRoom(struct BoardCable *cable, uint8_t room)
{
    cable->room = room;
    cable->roomSet = true;
}

void boardCablePoll(struct BoardCable *cable)
{
    if (!cable->port.ready(cable->port.context)) return;
    if (cable->unsent && cable->port.queue(cable->port.context, cable->unsentByte)) {
        cable->unsent = false;
        cable->port.flush(cable->port.context);
    }
    if (cable->state != BOARD_CABLE_HEADER || !cable->roomSet) return;
    bool queued = false;
    while (cable->headerSent < HEADER_LENGTH &&
           cable->port.queue(cable->port.context, cable->headerSent < sizeof(kHeader) ? kHeader[cable->headerSent]
                                                  : cable->headerSent == sizeof(kHeader) ? cable->room
                                                  : (uint8_t)(cable->seed >> (8 * (cable->headerSent - sizeof(kHeader) - 1))))) {
        ++cable->headerSent;
        queued = true;
    }
    if (queued) cable->port.flush(cable->port.context);
    uint8_t byte;
    while (cable->headerReceived < HEADER_LENGTH && cable->port.pop(cable->port.context, &byte)) {
        if (cable->headerReceived < 2 && byte != kHeader[cable->headerReceived]) {
            cable->state = BOARD_CABLE_MISMATCH;
            cable->peerVersion = byte;
            char line[96];
            snprintf(line, sizeof(line), "cable: the other board's stream began with %02X, not this cable's header", byte);
            trace(cable, line);
            return;
        }
        if (cable->headerReceived == 2) cable->peerVersion = byte;
        if (cable->headerReceived == 3) cable->peerRoom = byte;
        if (cable->headerReceived >= 4) cable->peerSeed |= (uint32_t)byte << (8 * (cable->headerReceived - 4));
        ++cable->headerReceived;
        if (cable->headerReceived == sizeof(kHeader) && cable->peerVersion != BOARD_CABLE_VERSION) break;
    }
    if (cable->headerReceived >= sizeof(kHeader) && cable->peerVersion != BOARD_CABLE_VERSION) {
        cable->state = BOARD_CABLE_MISMATCH;
        char line[96];
        snprintf(line, sizeof(line), "cable: the other board runs version %u of the cable, this one %u", cable->peerVersion,
                 BOARD_CABLE_VERSION);
        trace(cable, line);
        return;
    }
    if (cable->headerReceived < HEADER_LENGTH || cable->headerSent < HEADER_LENGTH) return;
    cable->state = BOARD_CABLE_RUN;
    cable->checking = cable->room && cable->peerRoom;
    char line[128];
    if (cable->checking) {
        snprintf(line, sizeof(line), "cable: the other board is there; the cartridge's room check is answered %02X (its own %02X)",
                 cable->peerRoom, cable->room);
    } else {
        snprintf(line, sizeof(line), "cable: the other board is there; the cartridges are linked");
    }
    trace(cable, line);
}

void boardCableTraceFlush(struct BoardCable *cable)
{
    if (!cable->traceLength) return;
    trace(cable, cable->traceLine);
    cable->traceLength = 0;
}

/* Diagnostic: the run that just ended, "given>answered" and how many times when more than once. */
static void traceRun(struct BoardCable *cable)
{
    if (!cable->runCount || cable->runsTraced >= TRACE_RUNS_MAX) return;
    char run[24];
    const int length = cable->runCount > 1
                           ? snprintf(run, sizeof(run), " %02X>%02X*%lu", cable->runGiven, cable->runReply, (unsigned long)cable->runCount)
                           : snprintf(run, sizeof(run), " %02X>%02X", cable->runGiven, cable->runReply);
    if (cable->traceLength + (unsigned)length >= sizeof(cable->traceLine)) boardCableTraceFlush(cable);
    if (!cable->traceLength) cable->traceLength = (unsigned)snprintf(cable->traceLine, sizeof(cable->traceLine), "cable bytes:");
    memcpy(cable->traceLine + cable->traceLength, run, (size_t)length + 1);
    cable->traceLength += (unsigned)length;
    if (++cable->runsTraced == TRACE_RUNS_MAX) {
        boardCableTraceFlush(cable);
        trace(cable, "cable bytes: the trace stops here");
    }
}

static bool run_over(const struct Gen2RunReader *reader)
{
    return reader->state == GEN2_RUN_DONE || reader->state == GEN2_RUN_BAD;
}

/* The first byte of a run, from either cartridge: carried over the air, or worked out here after a trade. */
static void decide(struct BoardCable *cable)
{
    cable->run = BOARD_CABLE_RUN_RELAYED;
    cable->feeding = false;
    cable->fed = 0;
    if (cable->refused || !cable->knownValid) return;
    uint8_t ownCheck, otherCheck;
    const int give = gen2SyncsTraded(&cable->ownSyncs, &ownCheck);
    const int take = gen2SyncsTraded(&cable->otherSyncs, &otherCheck);
    const char *why = NULL;
    if (give < 0 || take < 0 || ownCheck || otherCheck) {
        why = "the syncs before it are not a finished trade's";
    } else if (!(why = gen2TradeNeedsExchange(&cable->known[0], &cable->known[1], (unsigned)give, (unsigned)take)) &&
               (!gen2TradeAfter(&cable->known[0], &cable->known[1], (unsigned)give, (unsigned)take, &cable->expected[0]) ||
                !gen2TradeAfter(&cable->known[1], &cable->known[0], (unsigned)take, (unsigned)give, &cable->expected[1]))) {
        why = "the parties are not as expected";
    }
    char line[160];
    if (why) {
        ++cable->relayed;
        snprintf(line, sizeof(line), "cable: the cartridges' blocks go over the air: %s", why);
    } else {
        cable->run = BOARD_CABLE_RUN_PREDICTED;
        ++cable->predicted;
        snprintf(line, sizeof(line), "cable: a trade, this cartridge's slot %d for the other's %d: the other's blocks are worked out here",
                 give + 1, take + 1);
    }
    boardCableTraceFlush(cable);
    trace(cable, line);
}

/* Both cartridges' runs are over: they are known from now on, if read whole (and as worked out, when they were). */
static void finish_runs(struct BoardCable *cable)
{
    if (!run_over(&cable->ownRun) || !run_over(&cable->otherRun)) return;
    const bool whole = cable->ownRun.state == GEN2_RUN_DONE && cable->otherRun.state == GEN2_RUN_DONE;
    if (cable->run == BOARD_CABLE_RUN_PREDICTED) {
        const bool ownMatch = whole && gen2BlocksMatch(&cable->known[0], &cable->expected[0]);
        const bool otherMatch = whole && gen2BlocksMatch(&cable->known[1], &cable->expected[1]);
        cable->knownValid = ownMatch && otherMatch;
        cable->refused = !cable->knownValid;
        char line[200];
        if (cable->knownValid) {
            snprintf(line, sizeof(line), "cable: both cartridges' blocks came as worked out");
        } else {
            snprintf(line, sizeof(line), "cable: the blocks did not come as worked out (this cartridge's %s, the other's %s): no trades until "
                                         "both cartridges leave",
                     whole ? (ownMatch ? "matched" : "differed") : (cable->ownRun.state == GEN2_RUN_DONE ? "read" : "not read whole"),
                     whole ? (otherMatch ? "matched" : "differed") : (cable->otherRun.state == GEN2_RUN_DONE ? "read" : "not read whole"));
        }
        boardCableTraceFlush(cable);
        trace(cable, line);
    } else {
        cable->knownValid = whole;
    }
    cable->run = BOARD_CABLE_RUN_NONE;
    cable->feeding = false;
    cable->fed = 0;
    gen2RunReset(&cable->ownRun);
    gen2RunReset(&cable->otherRun);
    if (cable->room == COLOSSEUM) {
        cable->battle = true;
        battleClockBegin(&cable->clock, cable->seed <= cable->peerSeed); /* the lower seed looks first */
        cable->battleQuiet = false;
        cable->peerHas = false; /* the other's last block byte is not a battle action */
        boardCableTraceFlush(cable);
        trace(cable, "cable: a battle: the clock keeps to the cartridge's frames");
    }
}

/* One of the cartridge's bytes, outside its room check: its syncs, or its run. */
static void note_own(struct BoardCable *cable, uint8_t reply)
{
    switch (cable->ownRun.state) {
    case GEN2_RUN_IDLE:
        if (reply != PREAMBLE) {
            gen2SyncsFeed(&cable->ownSyncs, reply);
            return;
        }
        if (cable->run == BOARD_CABLE_RUN_NONE) decide(cable);
        cable->feeding = cable->run == BOARD_CABLE_RUN_PREDICTED;
        cable->battle = false;
        gen2RunFeed(&cable->ownRun, &cable->known[0], reply);
        return;
    case GEN2_RUN_READING:
        if (gen2RunFeed(&cable->ownRun, &cable->known[0], reply) != GEN2_RUN_READING) {
            gen2SyncsReset(&cable->ownSyncs);
            finish_runs(cable);
        }
        return;
    default: /* over, and the other's not yet */
        gen2SyncsFeed(&cable->ownSyncs, reply);
        return;
    }
}

/* One of the other side's bytes, as it is taken from the stream: its syncs, or its run. */
static void note_other(struct BoardCable *cable, uint8_t byte)
{
    switch (cable->otherRun.state) {
    case GEN2_RUN_IDLE:
        if (byte != PREAMBLE) {
            gen2SyncsFeed(&cable->otherSyncs, byte);
            return;
        }
        if (cable->run == BOARD_CABLE_RUN_NONE) decide(cable);
        gen2RunFeed(&cable->otherRun, &cable->known[1], byte);
        return;
    case GEN2_RUN_READING:
        if (gen2RunFeed(&cable->otherRun, &cable->known[1], byte) != GEN2_RUN_READING) {
            gen2SyncsReset(&cable->otherSyncs);
            finish_runs(cable);
        }
        return;
    default:
        gen2SyncsFeed(&cable->otherSyncs, byte);
        return;
    }
}

enum { RN_IDLE, RN_PREAMBLE, RN_LIST, RN_PAST };

static uint32_t mix32(uint32_t x)
{
    x += 0x9E3779B9u;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    return x ^ (x >> 16);
}

/* The list for the other cartridge's next run: the same on both boards, the two seeds being combined alike. Its numbers are 1 to $FC:
   no preamble or no-data byte (the games draw theirs below $FD), and no $00, which Gen 1 skips at the front of the list it copies. */
static void shared_list(struct BoardCable *cable)
{
    uint32_t state = (cable->seed ^ cable->peerSeed) + cable->rnRuns * 0x9E3779B9u;
    for (unsigned i = 0; i < BOARD_CABLE_RN_LENGTH; ++i) {
        state = mix32(state);
        cable->rnList[i] = (uint8_t)(1 + state % 0xFC);
    }
    char line[128];
    snprintf(line, sizeof(line), "cable: the other cartridge's random list is given as the boards' own (run %lu): %02X %02X %02X ...",
             (unsigned long)cable->rnRuns, cable->rnList[0], cable->rnList[1], cable->rnList[2]);
    boardCableTraceFlush(cable);
    trace(cable, line);
}

/* A cartridge stores the 17 bytes after the first $FD it hears in the block and copies the first ten numbers from them, so the preamble
   bytes it stores before the list must leave room for the numbers it uses (all but the last). A real cable gives it 6 to 8; the other
   cartridge's preamble can come here with more, its own first byte repeated while it waited. Past this many, the list begins in their
   place (each of the other's bytes is still given for one, the boards going byte for byte in a block). */
#define RN_PREAMBLE_STORED 6

/* One of the other side's bytes, as it is taken from the stream: `byte` becomes the byte the cartridge is given for it. A run's first
   block is its random list (its preamble bytes, then the numbers), which is given as the boards' own. */
static void shared_random(struct BoardCable *cable, uint8_t *byte)
{
    const bool stored = cable->block && cable->heard;
    switch (cable->rnState) {
    case RN_IDLE:
        if (*byte == PREAMBLE) {
            cable->rnState = RN_PREAMBLE;
            cable->rnStored = stored;
        }
        return;
    case RN_PREAMBLE:
        if (*byte == PREAMBLE && (!stored || cable->rnStored++ < RN_PREAMBLE_STORED)) return;
        if (*byte == NO_DATA) {
            cable->rnState = RN_IDLE;
            return;
        }
        shared_list(cable);
        ++cable->rnRuns;
        cable->rnIndex = 0;
        cable->rnState = RN_LIST;
        /* this is its first number */
        /* fall through */
    case RN_LIST:
        *byte = cable->rnList[cable->rnIndex++];
        if (cable->rnIndex == BOARD_CABLE_RN_LENGTH) cable->rnState = RN_PAST;
        return;
    default: /* the rest of the run, to its no-data byte */
        if (*byte == NO_DATA) cable->rnState = RN_IDLE;
        return;
    }
}

static bool pop_unit(struct BoardCable *cable, uint8_t *byte)
{
    if (!cable->port.pop(cable->port.context, byte)) return false;
    note_other(cable, *byte);
    shared_random(cable, byte);
    return true;
}

/* A predicted run, and the menu after it until both runs are checked: the cartridge is given the other's run as worked out, and
   otherwise nothing; the other's run is taken from the stream as it comes, for the check. */
static void prepare_predicted(struct BoardCable *cable, uint8_t *byte)
{
    uint8_t unit;
    while (cable->run == BOARD_CABLE_RUN_PREDICTED && !run_over(&cable->otherRun) && pop_unit(cable, &unit)) {
    }
    *byte = cable->feeding && cable->fed < GEN2_FEED_LENGTH ? gen2FeedByte(&cable->expected[1], cable->fed++) : NO_DATA;
}

/* No trades (refused): a pick is given a cancel, which sends the cartridge back to its menu; a cancel is given the other's choice, so
   that both leave together or both stay. Outside a sync, nothing. */
static void prepare_refused(struct BoardCable *cable, uint8_t *byte)
{
    uint8_t unit, own, other;
    while (pop_unit(cable, &unit)) {
    }
    *byte = NO_DATA;
    if (!gen2SyncsCurrent(&cable->ownSyncs, &own)) return;
    if (own <= LAST_SLOT) *byte = SYNC_BASE | CANCEL;
    else if (own == CANCEL && gen2SyncsCurrent(&cable->otherSyncs, &other)) *byte = SYNC_BASE | other;
}

bool boardCableOwnClock(struct BoardCable *cable, uint8_t offer)
{
    uint8_t last;
    if (offer == 0x00 && cable->battle) {
        cable->battle = false;
        cable->peerHas = false;
        boardCableTraceFlush(cable);
        trace(cable, "cable: the battle is over and the cartridge stays in the Colosseum; the cable goes on");
        return true;
    }
    if (offer != 0x00 || !gen2SyncsLast(&cable->ownSyncs, &last) || last != CANCEL) return false;
    gen2SyncsReset(&cable->ownSyncs);
    cable->refused = false;
    boardCableTraceFlush(cable);
    trace(cable, "cable: the cartridge has left its trade menu and stays in the room; the cable goes on");
    return true;
}

bool boardCableRunning(const struct BoardCable *cable)
{
    return cable->state == BOARD_CABLE_RUN;
}

bool boardCablePrepare(struct BoardCable *cable, uint8_t *byte, int64_t nowUs)
{
    if (cable->state != BOARD_CABLE_RUN || cable->unsent) return false;
    uint8_t next;
    if (cable->checking) {
        *byte = cable->peerRoom;
    } else if (!cable->started) {
        *byte = NO_DATA;
    } else if (cable->refused) {
        prepare_refused(cable, byte);
    } else {
        /* the other's run begins: carried over the air, or worked out here (and then not given) */
        if (cable->run == BOARD_CABLE_RUN_NONE && cable->otherRun.state == GEN2_RUN_IDLE &&
            cable->port.peek(cable->port.context, &next) && next == PREAMBLE)
            decide(cable);
        if (cable->run == BOARD_CABLE_RUN_PREDICTED) {
            prepare_predicted(cable, byte);
        } else if (cable->block && cable->heard) {
            if (!pop_unit(cable, byte)) {
                if (!cable->unpaced) return false;
                *byte = cable->given;
            }
            cable->unpaced = false;
        } else if (cable->battle) {
            /* the other side's byte until its next, each for BATTLE_HOLD_US at least; its action only once this cartridge is in its
               loop with its frames known (board_cable.h) */
            if ((!cable->peerHas || nowUs - cable->peerSinceUs >= BATTLE_HOLD_US) && pop_unit(cable, &next)) {
                if (!cable->peerHas || next != cable->peerByte) {
                    cable->peerSinceUs = nowUs;
                    cable->peerGiven = false;
                }
                cable->peerHas = true;
                cable->peerByte = next;
            }
            const bool action = cable->peerHas && (cable->peerByte & 0xF0) == 0x80;
            if (!cable->clock.looking && !cable->block) {
                if (!action && nowUs - cable->clock.sinceUs < BATTLE_FOLLOW_US) return false; /* the other board looks first */
                cable->clock.looking = true;
            }
            if (action && !cable->peerGiven && !battleClockInLoop(&cable->clock, nowUs)) {
                cable->peerSinceUs = nowUs; /* held from when it is first given */
                *byte = NO_DATA;
            } else {
                /* once given, until the other's next byte even with the cartridge out of its loop: held back again, it would come
                   back at its next loop as a new action */
                cable->peerGiven = cable->peerHas;
                *byte = cable->peerHas ? cable->peerByte : NO_DATA;
            }
        } else {
            while (cable->peerHas && cable->port.waiting(cable->port.context) > 1 && cable->port.peek(cable->port.context, &next) &&
                   next == cable->peerByte) {
                pop_unit(cable, &next);
                cable->peerAge = 0;
                ++cable->skipped;
            }
            if (pop_unit(cable, byte)) {
                cable->peerHas = true;
                cable->peerByte = *byte;
                cable->peerAge = 0;
            } else if (cable->peerHas && cable->peerAge + 1 < FRESH) {
                ++cable->peerAge;
                *byte = cable->peerByte;
            } else {
                *byte = NO_DATA;
                ++cable->repeated;
            }
            if (cable->run == BOARD_CABLE_RUN_PREDICTED) { /* a unit taken above began the other's run, which is not given */
                *byte = NO_DATA;
                cable->peerHas = false;
            }
        }
    }
    cable->givenBefore = cable->given;
    cable->given = *byte;
    return true;
}

void boardCableExchanged(struct BoardCable *cable, uint8_t reply, int64_t nowUs)
{
    ++cable->exchanges;
    if (cable->runCount && cable->given == cable->runGiven && reply == cable->runReply) {
        ++cable->runCount;
    } else {
        traceRun(cable);
        cable->runGiven = cable->given;
        cable->runReply = reply;
        cable->runCount = 1;
    }
    if (cable->checking) {
        cable->checkQuiet = reply == cable->room ? 0 : cable->checkQuiet + 1;
        if (cable->checkQuiet >= CHECK_GONE) {
            cable->checking = false;
            boardCableTraceFlush(cable);
            trace(cable, "cable: the cartridge has gone on from its room check; the cartridges are linked");
        }
        return;
    }
    cable->started = true;
    const bool battle = cable->battle && !cable->block;
    if (!battle) {
        battleClockNote(&cable->clock, reply, nowUs);
    } else {
        bool known;
        cable->battleQuiet = battleClockExchanged(&cable->clock, reply, nowUs, &known);
        if (known) {
            boardCableTraceFlush(cable);
            trace(cable, "cable: the cartridge's frames are known");
        }
        if (reply != NO_DATA && !battleClockTaken(&cable->clock, reply, nowUs, NULL)) return;
    }
    note_own(cable, reply);
    if (reply == NO_DATA) {
        cable->block = false;
    } else if (!cable->block && (reply == PREAMBLE || reply == MAIL_PREAMBLE || reply == MAIL_PREAMBLE_KR)) {
        /* The cartridge's own bytes go out one exchange late, so it began the block at the exchange before this one: given a
           preamble byte at either, it stores from then on. */
        cable->block = true;
        cable->heard = reply != PREAMBLE || cable->given == PREAMBLE || cable->givenBefore == PREAMBLE;
        cable->peerHas = false; /* the other's byte from before the block is not given after it */
    } else if (cable->block && !cable->heard) {
        /* Its first byte again, sent while it had none of the other's preamble: the other would store it. The one after the
           exchange that gives it one is that byte again too (late, as above), and the other stores it as a real cable's would; that
           exchange goes at once, with the last byte again if the other's next has not come, for the other may be waiting for it. */
        if (cable->given == PREAMBLE) {
            cable->heard = true;
            cable->unpaced = true;
        }
        ++cable->held;
        return;
    }
    if (cable->battle && !cable->block) {
        /* the other side gives this byte until the next: it goes when it changes */
        if (cable->battleQuiet || (cable->sentHas && reply == cable->lastSent)) {
            ++cable->unchanged;
            return;
        }
    } else if (!cable->block && cable->sentHas && reply == cable->lastSent && ++cable->sinceSent < HEARTBEAT) {
        ++cable->unchanged;
        return;
    }
    cable->sentHas = true;
    cable->lastSent = reply;
    cable->sinceSent = 0;
    if (cable->port.queue(cable->port.context, reply)) {
        /* a predicted run goes as fast as in a block with nothing to wait for: its bytes go out a few at a time */
        if (!cable->feeding || ++cable->unflushed >= FLUSH_EVERY || cable->ownRun.state != GEN2_RUN_READING) {
            cable->port.flush(cable->port.context);
            cable->unflushed = 0;
        }
    } else {
        cable->unsent = true;
        cable->unsentByte = reply;
    }
}

uint32_t boardCableGapUs(const struct BoardCable *cable, int64_t nowUs)
{
    if (cable->feeding && cable->fed < GEN2_FEED_LENGTH) return GAP_BYTE_US;
    if (cable->block && cable->heard) return GAP_BYTE_US;
    return cable->battle && !cable->block ? battleClockGapUs(&cable->clock, nowUs) : GAP_FRAME_US;
}
