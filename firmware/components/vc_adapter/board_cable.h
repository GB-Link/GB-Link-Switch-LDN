/* A link cable between two boards. Two boards whose cartridges wait at their Cable Club receptionists find each other over the air
 * (gbwrap.c: one hosts a room, the other joins it, as with a 3DS) and carry their cartridges' bytes in the Pia session's game stream,
 * one unit per byte. Each board clocks its own cartridge, which is player 2 on both sides, and gives it the other cartridge's bytes in
 * the order they were sent.
 *
 * Outside the blocks the clock keeps a master Game Boy's pace, a byte a frame, whether or not the other side's next byte has come.
 * There the cartridge's loops send their byte every frame and read the last one they got, and a cartridge that answers a sync second
 * shows its answer for only some ten frames (pret engine/link: WaitLinkTransfer), which a clock that waited for the air would miss.
 * Those loops send the same byte frame after frame, and the air between two boards carries far fewer units than a unit a frame each
 * way: a byte goes over when it changes, and again every HEARTBEAT exchanges while it stays the same. The other side gives its
 * cartridge that byte until a newer one comes, for as long as the repeats keep coming; when they stop (a unit lost, and the session
 * waiting to send it again) the cartridge gets no data ($FE), as from a partner that has not answered yet, for the old byte could be
 * taken by a sync that came after it (the syncs check the high nybble only). With more than one unit waiting, repeats of the other
 * side's last byte are skipped, so that a late burst does not leave the cartridge further behind, nor give it again a byte it has had
 * (a sync's answer that came before a lost unit, then once more after it, would be taken by the sync after).
 *
 * In a block, from the cartridge's first preamble byte ($FD, or $20 for Gen 2's mail, $52 in Korean) to its next no-data byte ($FE),
 * which it never sends inside one, every byte counts: each goes once, and the clock waits for it, the next going straight after. A
 * cartridge that begins its block before the other repeats its first byte until it is given a preamble byte (Serial_ExchangeBytes), and
 * the other stores everything after the first one it gets; of those repeats only the first is sent, and meanwhile the clock keeps the
 * frame's pace as outside the blocks (the cartridge takes nothing but a preamble byte then). The exchange after the one that gives it a
 * preamble byte goes without waiting: each side may be waiting for the other's next byte by then.
 *
 * Each side's stream starts with a header ("GB", the version, the cartridge's room, then a random seed), so that a board whose firmware
 * runs this cable otherwise, or not at all, is not taken for one.
 *
 * A player 2 game battles with the random list it is given in place of its own (pret Link_CopyRandomNumbers), and here both are
 * player 2: each would roll with the other's list, and the two battles would part at the first roll. So each board gives its
 * cartridge, in place of the other cartridge's list, one that both boards work out alike from the two seeds, a new one for each run,
 * as the GB-Link Pokémon web client gives both Game Boys its server's. The lists' values change, not when they go. (What else a
 * player 1 does first, a speed tie, say, the two games still see each from their own side.)
 *
 * In a Colosseum battle, from the end of its blocks until the cartridge clocks its own $00 after it (ExitLinkCommunications), the
 * clock keeps to the cartridge's frames and takes its bytes as battle_clock.h tells. Until a battle's first loop it clocks once a
 * second on one of the boards, the other waiting for the first action to come over. The other side's byte is given until its next,
 * which comes only when it changes, each for two frames at least, so that a loop sees it; its action only once this cartridge is in
 * its own loop with its frames known, so that the cartridge, which leaves its loop on the other's action, shows its own while the
 * clock keeps up.
 *
 * The room check of a Gen 2 cartridge at its receptionist (pret engine/link/link.asm, CheckBothSelectedSameRoom) is answered by the
 * board, with the other cartridge's room from its header, and only then do the bytes go through. The check takes three bytes from
 * the other side (Serial_ExchangeSyncBytes: the first is ignored) and stops at the first that has the room, and the cartridges come to
 * the cable each part way through it, after the board answered their sync: through the cable, one could pass on a byte of the
 * other's and go quiet before the other had any of its own.
 *
 * After a trade in a Gen 2 Trade Center both cartridges send all their blocks again, a round trip on the air for each byte. Each board
 * keeps both cartridges' last blocks, and when the syncs before the run show a finished trade (gen2_trade.h: the picks), both work out
 * the two runs to come. Each gives its cartridge the other's at once, as fast as in a block, and sends its own cartridge's run on as
 * before, in bursts; the other's run, when it comes, is not given but checked. A pick at the trade menu waits until both runs are in:
 * if either is not as worked out, the cartridges hold different parties, and from then on neither may trade: each board gives its
 * cartridge a cancel for a pick, and for a cancel the other's choice (a pick keeps both at the menu, a cancel takes both out), until
 * both leave. Both boards check both runs, so both come to the same verdict without a word between them. A trade the model does not
 * follow (gen2TradeNeedsExchange) is carried over the air as before. */
#ifndef BOARD_CABLE_H
#define BOARD_CABLE_H

#include <stdbool.h>
#include <stdint.h>

#include <mgba/internal/gb/sio/uds-cable.h>

#include "battle_clock.h"
#include "gen2_trade.h"

#define BOARD_CABLE_VERSION 6

/* The session's wait for a unit's ack before it sends the unit again (UDSSessionConfig.unitResendMs). A unit lost on the air holds
 * up every unit after it until then; the session's own 500 ms is longer than a Gen 2 cartridge waits at its table for the other's second
 * sync (CheckLinkTimeout_Gen2: 50 frames). The other board acks a unit in some 4 ms, and in all but a few in 16. */
#define BOARD_CABLE_RESEND_MS 40

/* The numbers in a random list (SERIAL_RNS_LENGTH, both generations). */
#define BOARD_CABLE_RN_LENGTH 10

/* How the cartridges' runs of blocks now going are carried. */
enum BoardCableRun {
    BOARD_CABLE_RUN_NONE,      /* no run is going */
    BOARD_CABLE_RUN_RELAYED,   /* over the air, byte by byte */
    BOARD_CABLE_RUN_PREDICTED, /* worked out here: the other's run is given at once, and checked when it comes */
};

enum BoardCableState {
    BOARD_CABLE_HEADER,   /* the header goes out once the stream is up, and the other side's is read */
    BOARD_CABLE_RUN,      /* the cartridges' bytes */
    BOARD_CABLE_MISMATCH, /* the other side's stream did not start with this cable's header */
};

struct BoardCable {
    struct UDSUnitPort port;
    enum BoardCableState state;
    unsigned headerSent;
    unsigned headerReceived;
    bool started;          /* the cartridge has had its first exchange, which had nothing from the other side yet ($FE) */
    bool unsent;           /* the cartridge's last byte did not fit in the stream's window: it goes before the next exchange */
    uint8_t unsentByte;
    bool block;            /* the cartridge is in a block: the clock goes byte after byte */
    bool heard;            /* in a block begun with $FD: the cartridge has been given a preamble byte, and stores from then on */
    bool unpaced;          /* its next exchange goes whether or not the other's byte has come (the one after it was given one) */
    bool roomSet;          /* boardCableSetRoom was called: the header can go */
    uint8_t room;          /* the cartridge's room byte (Gen 2, D0 plus the room), 0 for none */
    uint8_t peerRoom;      /* the other cartridge's, from its header */
    bool checking;         /* the cartridge's room check is answered with peerRoom; its bytes are not sent */
    unsigned checkQuiet;   /* its replies in a row since then without its room byte (CHECK_GONE, and it has gone on) */
    uint8_t peerVersion;   /* the other side's header: its version (BOARD_CABLE_MISMATCH: its first unit that was not ours) */
    uint32_t exchanges;
    uint32_t repeated;     /* outside the blocks: exchanges given no data, the other side's byte having gone stale */
    uint32_t skipped;      /* outside the blocks: repeats of the other side's byte skipped while more waited */
    uint32_t unchanged;    /* outside the blocks: the cartridge's byte not sent, being the one last sent */
    bool peerHas;          /* outside the blocks: a byte of the other side's has come ... */
    uint8_t peerByte;      /* ... this one, the last */
    unsigned peerAge;      /* exchanges since a unit last came (FRESH, and it has gone stale) */
    bool sentHas;          /* a byte of the cartridge's has been sent ... */
    uint8_t lastSent;      /* ... this one, the last */
    unsigned sinceSent;    /* exchanges since then (HEARTBEAT, and it goes again) */
    uint32_t held;         /* the cartridge's first preamble byte again, before it had one of the other's: not sent */
    uint8_t given;         /* the byte the cartridge was given at its last exchange */
    uint8_t givenBefore;   /* and at the one before */
    /* The random lists (a run's first block: preamble bytes, then BOARD_CABLE_RN_LENGTH numbers) */
    uint32_t seed;                            /* this board's, in its header */
    uint32_t peerSeed;                        /* the other's */
    uint8_t rnState;                          /* where the other cartridge's run is, as its bytes are taken from the stream */
    uint8_t rnIndex;                          /* its numbers taken */
    uint8_t rnStored;                         /* its preamble bytes this cartridge has stored (given in its block) */
    uint32_t rnRuns;                          /* its runs, for each its own list */
    uint8_t rnList[BOARD_CABLE_RN_LENGTH];    /* the list given in place of its numbers */
    /* A Gen 2 battle (the Colosseum, from the end of its blocks to the cartridge's own $00 after it): the clock keeps to its frames */
    bool battle;
    struct BattleClock clock;  /* (its exchanges noted outside a battle too) */
    int64_t peerSinceUs;       /* the other side's byte has been given since */
    bool peerGiven;            /* ... and given at least once */
    bool battleQuiet;          /* the last reply is no news for the other side (battleClockExchanged) */
    /* Gen 2 Trade Center runs (gen2_trade.h) */
    struct Gen2Blocks known[2];    /* the last runs read, [0] this cartridge's, [1] the other's */
    bool knownValid;               /* both read whole, and as worked out when they were */
    struct Gen2Blocks expected[2]; /* a predicted run's: as worked out; [1] is given to the cartridge */
    struct Gen2RunReader ownRun, otherRun;
    struct Gen2Syncs ownSyncs, otherSyncs;
    enum BoardCableRun run;
    bool feeding;                  /* the cartridge's predicted run has begun: it is given expected[1] */
    unsigned fed;                  /* bytes of it given */
    unsigned unflushed;            /* the cartridge's bytes queued in a predicted run and not yet sent */
    bool refused;                  /* a predicted run did not come as worked out: no trades until the cartridges leave */
    uint32_t predicted, relayed;   /* runs after a trade carried each way */
    /* Diagnostic: the exchanges as runs of the same byte given and answered, traced a line at a time (boardCableTraceFlush). */
    uint8_t runGiven, runReply;
    uint32_t runCount;
    unsigned runsTraced;
    char traceLine[176];
    unsigned traceLength;
};

/* `seed`: this board's, random; the random lists given are worked out from it and the other board's. */
void boardCableInit(struct BoardCable *cable, const struct UDSUnitPort *port, uint32_t seed);

/* The cartridge's room byte for the header: the D-range byte a Gen 2 cartridge sends while it waits at its receptionist for the other
 * one's (Link_EnsureSync), or 0 when it has no room check (Gen 1, the Time Capsule). The header waits for it. */
void boardCableSetRoom(struct BoardCable *cable, uint8_t room);

/* Sends the header once the stream is up and reads the other side's. Call every pass. */
void boardCablePoll(struct BoardCable *cable);

/* True once both headers are through: the cartridge is clocked by the cable from now on. */
bool boardCableRunning(const struct BoardCable *cable);

/* The byte for the cartridge's next exchange. False when there is none yet: in a block, while the other cartridge's next byte has
 * not come (the clock waits; the cartridge, the slave, waits armed). */
bool boardCablePrepare(struct BoardCable *cable, uint8_t *byte, int64_t nowUs);

/* The cartridge's byte from that exchange, for the other side; `nowUs` is when it ended. */
void boardCableExchanged(struct BoardCable *cable, uint8_t reply, int64_t nowUs);

/* The cartridge clocked a byte of its own (`offer`). True when it is leaving its trade menu or a battle: once both cartridges have
 * synced CANCEL, and after a battle, it clocks one $00 (pokecrystal ExitLinkCommunications) and stays in the room, where its player
 * may sit down again; the cable goes on, and trades are no longer refused. False otherwise: a second $00 is its leaving the room
 * (WaitForOtherPlayerToExit), and $01 is its offer at a receptionist; the cable is over. */
bool boardCableOwnClock(struct BoardCable *cable, uint8_t offer);

/* Diagnostic: traces the runs not yet traced. */
void boardCableTraceFlush(struct BoardCable *cable);

/* How long the clock waits from `nowUs` (just after an exchange), in microseconds. */
uint32_t boardCableGapUs(const struct BoardCable *cable, int64_t nowUs);

#endif
