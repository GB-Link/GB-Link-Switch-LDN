/* The board's clock for a player 2 cartridge in a Gen 2 link battle, wherever its partner is (another board, board_cable.h, or a 3DS,
 * uds_battle.h).
 *
 * A Gen 2 battle animation's VBlank (VBlank_Cutscene, and VBlank_CutsceneCGB in Crystal) reads the interrupt flags, clears them and
 * writes some back, once in Gold and Silver and twice in Crystal (again after its sound update). A byte that ends in between loses its
 * serial interrupt, and a player 2 is armed for its next byte only by that interrupt: it never takes another, and the battle stops at
 * its next turn. A player 1 clocks only in its link loops, where the game is not animating; a board that clocks a frame's pace through
 * the animations meets those instants within minutes. So in a Colosseum battle, from the end of its blocks until it is over, the clock
 * keeps to the cartridge's frames: in its link loops it goes every BATTLE_FAST_US, and the first of its actions ($8x) each frame shows
 * when the loop ran; away from them it goes once a frame, in the part of the frame the instants never reach. From the loop's last
 * frames on (its $00s), the fast clock keeps out of their part too, for an animation may follow. Until a battle's first loop the
 * frames are unknown: there is no clock while its opening animates (it runs by itself, the same time each battle, before either player
 * can choose), and then only once a second while the board is looking (battleClockBegin).
 *
 * A byte read from a cartridge that has not re-armed yet reads $00, and one that re-arms in the middle of a byte gives its reply split
 * over two, shifted ($FE as 3F 80, say: a move): the cartridge's own bytes come in every frame of its loop, its action for eleven at
 * least and its $00s for ten, so one goes on only once read in three frames running: its action over any other bytes between, any
 * other byte with no action between (battleClockTaken). */
#ifndef BATTLE_CLOCK_H
#define BATTLE_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

/* The board that does not look first starts once the other side's action has come, or this long after the blocks. */
#define BATTLE_FOLLOW_US 60000000

struct BattleClock {
    int64_t sinceUs;           /* the battle's blocks ended */
    bool looking;              /* the cartridge is clocked before its frames are known */
    bool phaseKnown;           /* the cartridge's frames are known since then: */
    int64_t phaseUs;           /* a moment its link loop ran (LinkTransfer), give or take a millisecond */
    uint8_t phaseSamples;      /* the first few samples of that moment, of which the middle one is taken */
    int64_t phaseFirst[3];
    int64_t linkedUs;          /* its last byte other than $FE, the first of a frame in its link loop */
    bool acking;               /* that byte was $00: the loop's last frames (LinkDataReceived) */
    int64_t lastUs, beforeUs;  /* its last two exchanges (battleClockNote outside a battle) */
    uint8_t lastReply;
    uint8_t act, actReads;     /* the cartridge's last action read, in this many frames running ... */
    int64_t actUs;             /* ... the last of them then */
    uint8_t odd, oddReads;     /* its last other byte read (not $FE), in this many frames running with no action between ... */
    int64_t oddUs;             /* ... the last of them then */
    uint32_t lone;             /* bytes read in too few frames running to be the cartridge's: not taken */
};

/* An exchange outside a battle: the clock keeps the last two, from which a battle's first moment is sampled. */
void battleClockNote(struct BattleClock *clock, uint8_t reply, int64_t nowUs);

/* The battle's blocks are over (at the last exchange noted): the frames are unknown. `looking`: clocked once a second after its opening
 * (else not at all until the caller sets `looking`). */
void battleClockBegin(struct BattleClock *clock, bool looking);

/* An exchange in the battle, outside a block: its frames from its link loop's bytes. True when the reply is no news for the other side
 * ($FE, or a byte no loop sends, read shifted). `known` (may be NULL) is set when its frames have just become known. */
bool battleClockExchanged(struct BattleClock *clock, uint8_t reply, int64_t nowUs, bool *known);

/* Counts a read of one of the cartridge's bytes in the battle (not $FE). True once it is taken (read in BATTLE_TAKE_READS frames
 * running). `frames` (may be NULL): the frames it was read in to hand on now: all of them when it has just been taken, one for each
 * frame after, none for a read again in a frame already counted, or before it is taken. */
bool battleClockTaken(struct BattleClock *clock, uint8_t reply, int64_t nowUs, unsigned *frames);

/* The cartridge is in its link loop with its frames sampled: the other side's action may be given to it now. */
bool battleClockInLoop(const struct BattleClock *clock, int64_t nowUs);

/* How long the clock waits from `nowUs` (just after an exchange), in microseconds. */
uint32_t battleClockGapUs(const struct BattleClock *clock, int64_t nowUs);

#endif
