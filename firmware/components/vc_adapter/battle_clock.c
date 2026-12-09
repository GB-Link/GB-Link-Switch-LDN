/* The board's clock for a player 2 cartridge in a Gen 2 link battle (battle_clock.h). */
#include "battle_clock.h"

#define NO_DATA 0xFE
/* A Game Boy frame: 70224 cycles at 4194304 Hz, in nanoseconds. */
#define FRAME_NS 16742706
/* In the cartridge's link loops the clock goes this often; it is in one while a byte other than $FE came in the last BATTLE_LINKED_US
   (one comes a frame there, then $FE until the next frame's). One comes BATTLE_LOOP_FRAME_US after the one before at most
   (LinkTransfer's spread in the frame, and two exchanges). */
#define BATTLE_FAST_US 2000
#define BATTLE_LINKED_US 40000
#define BATTLE_LOOP_FRAME_US 20000
/* Away from its loops, the clock goes this long after the moment a loop ran (LinkTransfer, 1.5 to 3.7 ms after VBlank). An animation's
   VBlank loses an interrupt in a window 0.1 to 1 ms after VBlank, and in Crystal in a second one after its sound update, 0.5 to 7 ms
   after: this is 3 ms clear of both, with the moment's spread and a clock that goes up to 2 ms late. */
#define BATTLE_SAFE_US 8500
/* From a loop's last frames on, no clock is set to go from this long before a loop's moment until this long after it (both windows,
   as above): an animation may follow them. */
#define BATTLE_SHUN_BEFORE_US 5500
#define BATTLE_SHUN_AFTER_US 5500
/* A loop runs late at times (some 5% of its frames, up to 7 ms, in a frame the game took longer over): the moment is first the middle
   of its first three samples, and then a sample moves it by a quarter of the difference, taken at most this far. The frames move only
   with the LCD off, at a battle's start and end. */
#define BATTLE_PULL_US 1500
/* The frames unknown: no clock for this long after the blocks, while the battle's opening animates (in a link battle its text goes on
   by itself, PromptButton: its transition 3 to 6 s after the blocks, both sides sending out a Pokémon at some 15 and 20 s, the first
   menu at 21 s), then once every BATTLE_BLIND_US while looking. Each clock shows what the one before found. */
#define BATTLE_QUIET_US 23000000
#define BATTLE_BLIND_US 1000000
/* The other side's action is given only once this cartridge is in its loop and that many of its frames are sampled. */
#define BATTLE_GIVE_AFTER 3
/* A byte of the cartridge's other than $FE goes on once read in BATTLE_TAKE_READS frames running, each within BATTLE_AGAIN_US of the
   one before; read again sooner than BATTLE_AGAIN_MIN_US, it may be the idle line read twice in one long VBlank. */
#define BATTLE_TAKE_READS 3
#define BATTLE_AGAIN_MIN_US 7000
#define BATTLE_AGAIN_US 100000

void battleClockNote(struct BattleClock *clock, uint8_t reply, int64_t nowUs)
{
    clock->beforeUs = clock->lastUs;
    clock->lastUs = nowUs;
    clock->lastReply = reply;
}

void battleClockBegin(struct BattleClock *clock, bool looking)
{
    clock->sinceUs = clock->lastUs;
    clock->phaseKnown = false;
    clock->phaseSamples = 0;
    clock->looking = looking;
    clock->linkedUs = clock->lastUs - BATTLE_LINKED_US;
    clock->acking = false;
    clock->actReads = clock->oddReads = 0;
}

/* `us` as a distance within a frame, half a frame either way. */
static int64_t frame_offset_us(int64_t us)
{
    int64_t ns = (us * 1000) % FRAME_NS;
    if (ns < 0) ns += FRAME_NS;
    if (ns > FRAME_NS / 2) ns -= FRAME_NS;
    return ns / 1000;
}

/* The first of its actions in a frame was set (LinkTransfer) between the exchange before last and the last one, the bytes going out
   one exchange late; its $00s are not taken, for the clock keeps clear of the frames' start in them. */
bool battleClockExchanged(struct BattleClock *clock, uint8_t reply, int64_t nowUs, bool *known)
{
    if (known) *known = false;
    if (reply != NO_DATA && reply != 0x00 && (reply & 0xF0) != 0x80) reply = NO_DATA; /* not a loop's: a byte read shifted */
    if (reply != NO_DATA) {
        if (reply != 0x00 && clock->lastReply == NO_DATA && clock->lastUs - clock->beforeUs <= 2 * BATTLE_FAST_US) {
            const int64_t sample = (clock->beforeUs + clock->lastUs) / 2;
            if (clock->phaseSamples < 3) {
                /* the middle of the samples so far, as distances from the first */
                clock->phaseFirst[clock->phaseSamples++] = sample;
                int64_t o[3] = {0, 0, 0};
                for (int i = 1; i < clock->phaseSamples; ++i) o[i] = frame_offset_us(clock->phaseFirst[i] - clock->phaseFirst[0]);
                int64_t middle = 0;
                if (clock->phaseSamples == 2) middle = o[1] / 2;
                if (clock->phaseSamples == 3) {
                    const int64_t lo = o[1] < o[2] ? o[1] : o[2], hi = o[1] < o[2] ? o[2] : o[1];
                    middle = 0 < lo ? lo : 0 > hi ? hi : 0;
                }
                clock->phaseUs = clock->phaseFirst[0] + middle;
                if (!clock->phaseKnown) {
                    clock->phaseKnown = true;
                    if (known) *known = true;
                }
            } else {
                int64_t d = frame_offset_us(sample - clock->phaseUs);
                const int64_t at = sample - d; /* the known moment, whole frames on, by the sample */
                if (d > BATTLE_PULL_US) d = BATTLE_PULL_US;
                if (d < -BATTLE_PULL_US) d = -BATTLE_PULL_US;
                clock->phaseUs = at + d / 4;
            }
        }
        clock->linkedUs = nowUs;
        clock->acking = reply == 0x00;
    }
    clock->beforeUs = clock->lastUs;
    clock->lastUs = nowUs;
    clock->lastReply = reply;
    return reply == NO_DATA;
}

/* A read in its run: `frames` as battleClockTaken's. */
static bool battle_read(uint8_t *last, uint8_t *reads, int64_t *at, uint8_t reply, int64_t nowUs, uint32_t *lone, unsigned *frames)
{
    if (*reads && reply == *last && nowUs - *at < BATTLE_AGAIN_US) {
        if (nowUs - *at < BATTLE_AGAIN_MIN_US) { /* the same frame */
            *frames = 0;
            return *reads >= BATTLE_TAKE_READS;
        }
        if (*reads < 255) ++*reads;
    } else {
        if (*reads && *reads < BATTLE_TAKE_READS) ++*lone;
        *last = reply;
        *reads = 1;
    }
    *at = nowUs;
    *frames = *reads == BATTLE_TAKE_READS ? BATTLE_TAKE_READS : *reads > BATTLE_TAKE_READS ? 1 : 0;
    return *reads >= BATTLE_TAKE_READS;
}

bool battleClockTaken(struct BattleClock *clock, uint8_t reply, int64_t nowUs, unsigned *frames)
{
    unsigned unused;
    if (!frames) frames = &unused;
    if ((reply & 0xF0) == 0x80) {
        if (clock->oddReads && clock->oddReads < BATTLE_TAKE_READS) ++clock->lone;
        clock->oddReads = 0;
        return battle_read(&clock->act, &clock->actReads, &clock->actUs, reply, nowUs, &clock->lone, frames);
    }
    return battle_read(&clock->odd, &clock->oddReads, &clock->oddUs, reply, nowUs, &clock->lone, frames);
}

bool battleClockInLoop(const struct BattleClock *clock, int64_t nowUs)
{
    return clock->phaseSamples >= BATTLE_GIVE_AFTER && nowUs - clock->linkedUs < BATTLE_LINKED_US;
}

/* The first moment from `earliestUs` on that is `offsetUs` after a loop's moment, a frame's whole number of times on from the one
   known. */
static int64_t battle_next_us(const struct BattleClock *clock, int64_t earliestUs, int64_t offsetUs)
{
    const int64_t earliestNs = (earliestUs - clock->phaseUs - offsetUs) * 1000;
    int64_t frames = earliestNs / FRAME_NS;
    if (frames * FRAME_NS < earliestNs) ++frames;
    return clock->phaseUs + offsetUs + frames * FRAME_NS / 1000;
}

uint32_t battleClockGapUs(const struct BattleClock *clock, int64_t nowUs)
{
    if (nowUs - clock->linkedUs < BATTLE_LINKED_US) {
        const int64_t at = nowUs + BATTLE_FAST_US;
        if (!clock->phaseKnown || (!clock->acking && at - clock->linkedUs < BATTLE_LOOP_FRAME_US)) return BATTLE_FAST_US;
        const int64_t shunEnd = battle_next_us(clock, at, BATTLE_SHUN_AFTER_US);
        return (uint32_t)(shunEnd - at < BATTLE_SHUN_BEFORE_US + BATTLE_SHUN_AFTER_US ? shunEnd - nowUs : BATTLE_FAST_US);
    }
    if (clock->phaseKnown) return (uint32_t)(battle_next_us(clock, nowUs + BATTLE_FAST_US, BATTLE_SAFE_US) - nowUs);
    if (nowUs - clock->sinceUs < BATTLE_QUIET_US) return (uint32_t)(clock->sinceUs + BATTLE_QUIET_US - nowUs);
    return BATTLE_BLIND_US;
}
