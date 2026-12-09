/* The board's clock for its cartridge, player 2, in a Gen 2 link battle with a 3DS (its game player 1): from the end of the
 * Colosseum's blocks, while the wire is in the battle (UDSWire.battle), the clock keeps to the cartridge's frames and takes its bytes
 * as battle_clock.h tells, between the wire's clock rules (uds-clock.h) and the link port. The board looks for the cartridge's
 * first action on its own, once a second after the battle's opening: the 3DS's game sends nothing before its player has chosen. The
 * 3DS's action is given only once the cartridge is in its own loop with its frames known. */
#ifndef UDS_BATTLE_H
#define UDS_BATTLE_H

#include <stdbool.h>
#include <stdint.h>

#include <mgba/internal/gb/sio/uds-clock.h>

#include "battle_clock.h"

struct UdsBattle {
    bool on; /* the wire is in a battle */
    struct BattleClock clock;
};

void udsBattleInit(struct UdsBattle *battle);

/* The byte udsClockPrepare gave, as it goes to the cartridge. */
void udsBattlePrepare(struct UdsBattle *battle, const struct UDSClock *clock, int64_t nowUs, uint8_t *byte);

/* The exchange's reply, in place of udsClockExchanged: in a battle only the cartridge's bytes taken reach the wire. */
void udsBattleExchanged(struct UdsBattle *battle, struct UDSClock *clock, uint32_t nowMs, int64_t nowUs, uint8_t reply);

/* In a battle: how long the clock waits from `nowUs` (just after an exchange), in microseconds. False when not in one (the wire's own
 * gaps then, udsClockGap). */
bool udsBattleGapUs(struct UdsBattle *battle, const struct UDSClock *clock, int64_t nowUs, uint32_t *gapUs);

#endif
