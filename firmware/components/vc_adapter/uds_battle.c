/* The board's clock for its cartridge in a Gen 2 link battle with a 3DS (uds_battle.h). */
#include "uds_battle.h"

#include <string.h>

#define NO_DATA 0xFE

void udsBattleInit(struct UdsBattle *battle)
{
    memset(battle, 0, sizeof(*battle));
}

/* The wire left the battle on its own (the session went down, a menu, a raw exchange, another sync). */
static bool battle_on(struct UdsBattle *battle, const struct UDSClock *clock)
{
    if (battle->on && !clock->wire->battle) battle->on = false;
    return battle->on;
}

void udsBattlePrepare(struct UdsBattle *battle, const struct UDSClock *clock, int64_t nowUs, uint8_t *byte)
{
    if (!battle_on(battle, clock)) return;
    if (clock->wire->phase == UDS_WIRE_SYNC && (*byte & 0xF0) == 0x80 && !battleClockInLoop(&battle->clock, nowUs)) *byte = NO_DATA;
}

void udsBattleExchanged(struct UdsBattle *battle, struct UDSClock *clock, uint32_t nowMs, int64_t nowUs, uint8_t reply)
{
    if (!battle_on(battle, clock)) {
        battleClockNote(&battle->clock, reply, nowUs);
        udsClockExchanged(clock, nowMs, reply);
        if (clock->wire->battle) {
            battle->on = true;
            battleClockBegin(&battle->clock, true);
        }
        return;
    }
    battleClockExchanged(&battle->clock, reply, nowUs, NULL);
    unsigned frames = 0;
    if (reply != NO_DATA && battleClockTaken(&battle->clock, reply, nowUs, &frames) && frames) {
        udsClockExchanged(clock, nowMs, reply); /* once a frame: the wire counts nothing in a battle (uds-wire.c _battleSyncByte) */
    } else {
        ++clock->quiet;
    }
}

bool udsBattleGapUs(struct UdsBattle *battle, const struct UDSClock *clock, int64_t nowUs, uint32_t *gapUs)
{
    if (!battle_on(battle, clock)) return false;
    *gapUs = battleClockGapUs(&battle->clock, nowUs);
    return true;
}
