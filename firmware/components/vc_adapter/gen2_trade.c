/* Gen 2 Trade Center: a trade's blocks worked out (gen2_trade.h). */
#include "gen2_trade.h"

#include <stddef.h>
#include <string.h>

#define PREAMBLE 0xFD
#define NO_DATA 0xFE
#define TERMINATOR 0xFF
#define MAIL_PREAMBLE 0x20

#define PARTY_SLOTS 6
#define MON_LENGTH 48  /* PARTYMON_STRUCT_LENGTH */
#define NAME_LENGTH 11 /* NAME_LENGTH, MON_NAME_LENGTH */

/* The party block: the preamble, the player's name, the party count, species list and its end, the player ID, the structs, their
   OT names, their nicknames. */
#define P_COUNT 17
#define P_SPECIES 18
#define P_ID 25
#define P_MONS 27
#define P_OTS (P_MONS + MON_LENGTH * PARTY_SLOTS)
#define P_NICKS (P_OTS + NAME_LENGTH * PARTY_SLOTS)

/* FixDataForLinkTransfer: the player ID and the structs may not carry $FE; each becomes $FF, listed by its place, counted from 1, in
   two parts (the second from SERIAL_PATCH_DATA_SIZE on), each ending $FF. The list starts at wPlayerPatchLists + SERIAL_RNS_LENGTH. */
#define PATCHED_LENGTH (2 + MON_LENGTH * PARTY_SLOTS)
#define PATCH_SPLIT 0xFC
#define PATCH_LIST_START 10
#define PATCH_PREAMBLE 3

/* The mail block: the preamble, six messages (MAIL_MSG_LENGTH + 1), six authors' records (the rest of a mailmsg), then where those had
   $FE (they carry $FF there; places counted from 1, ending $FF). Messages carry $21 for $FE instead. */
#define MAIL_PREAMBLE_LENGTH 5
#define MSG_LENGTH 33
#define META_LENGTH 14
#define M_MSGS MAIL_PREAMBLE_LENGTH
#define M_META (M_MSGS + MSG_LENGTH * PARTY_SLOTS)
#define M_PATCH (M_META + META_LENGTH * PARTY_SLOTS)
#define META_NATIONALITY 8 /* mailmsg: the author's name (PLAYER_NAME_LENGTH), then the nationality */

#define MON_HAPPINESS 27
#define BASE_HAPPINESS 70
#define EGG 0xFD
#define EVERSTONE 0x70
#define MEW 151
#define CELEBI 251

static const uint8_t kPreambleLength[3] = {7, 6, 3};
static const uint16_t kBlockLength[3] = {GEN2_RN_LENGTH, GEN2_PARTY_LENGTH, GEN2_PATCH_LENGTH};

static uint8_t *section_block(struct Gen2Blocks *blocks, unsigned section)
{
    return section == 0 ? blocks->rn : section == 1 ? blocks->party : blocks->patch;
}

void gen2RunReset(struct Gen2RunReader *reader)
{
    memset(reader, 0, sizeof(*reader));
}

enum Gen2RunState gen2RunFeed(struct Gen2RunReader *reader, struct Gen2Blocks *blocks, uint8_t byte)
{
    if (reader->state == GEN2_RUN_IDLE) {
        if (byte != PREAMBLE) return reader->state;
        reader->state = GEN2_RUN_READING;
        reader->section = 0;
        reader->at = 0;
        reader->preamble = 1;
        return reader->state;
    }
    if (reader->state != GEN2_RUN_READING) return reader->state;
    if (byte == NO_DATA && reader->section != 5) {
        reader->state = GEN2_RUN_BAD;
        return reader->state;
    }
    if (reader->section < 3) {
        uint8_t *block = section_block(blocks, reader->section);
        const unsigned pre = kPreambleLength[reader->section];
        if (!reader->at) {
            if (byte == PREAMBLE) {
                ++reader->preamble;
                return reader->state;
            }
            if (reader->preamble < pre) {
                reader->state = GEN2_RUN_BAD;
                return reader->state;
            }
            memset(block, PREAMBLE, pre);
            reader->at = pre;
        }
        block[reader->at++] = byte;
        if (reader->at == kBlockLength[reader->section]) {
            ++reader->section;
            reader->at = 0;
            reader->preamble = 0;
        }
    } else if (reader->section == 3) {
        if (byte != MAIL_PREAMBLE) reader->state = GEN2_RUN_BAD;
        else reader->section = 4;
    } else if (reader->section == 4) {
        blocks->mail[reader->at++] = byte;
        if (reader->at == GEN2_MAIL_LENGTH) reader->section = 5;
    } else {
        reader->state = byte == NO_DATA ? GEN2_RUN_DONE : GEN2_RUN_BAD;
    }
    return reader->state;
}

uint8_t gen2FeedByte(const struct Gen2Blocks *blocks, unsigned at)
{
    if (at == 0) return PREAMBLE;
    at -= 1;
    if (at < GEN2_RN_LENGTH) return blocks->rn[at];
    at -= GEN2_RN_LENGTH;
    if (at == 0) return PREAMBLE;
    at -= 1;
    if (at < GEN2_PARTY_LENGTH) return blocks->party[at];
    at -= GEN2_PARTY_LENGTH;
    if (at == 0) return PREAMBLE;
    at -= 1;
    if (at < GEN2_PATCH_LENGTH) return blocks->patch[at];
    at -= GEN2_PATCH_LENGTH;
    if (at == 0) return MAIL_PREAMBLE;
    at -= 1;
    if (at < GEN2_MAIL_LENGTH) return blocks->mail[at];
    return NO_DATA;
}

/* The party block with its $FE put back (Gen2ToGen2LinkComms, after Link_CopyOTData). */
static bool party_unpatched(const struct Gen2Blocks *blocks, uint8_t *party)
{
    memcpy(party, blocks->party, GEN2_PARTY_LENGTH);
    unsigned part = 0;
    for (unsigned i = PATCH_PREAMBLE; i < GEN2_PATCH_LENGTH && part < 2; ++i) {
        const uint8_t c = blocks->patch[i];
        if (c == 0 || c == PREAMBLE || c == NO_DATA) continue;
        if (c == TERMINATOR) {
            ++part;
            continue;
        }
        const unsigned at = part * PATCH_SPLIT + c - 1;
        if (at >= PATCHED_LENGTH) return false;
        party[P_ID + at] = NO_DATA;
    }
    return part == 2;
}

/* FixDataForLinkTransfer on a party block that carries its $FE. */
static void party_patched(uint8_t *party, uint8_t *patch)
{
    memset(patch, 0, GEN2_PATCH_LENGTH);
    memset(patch, PREAMBLE, PATCH_PREAMBLE);
    unsigned out = PATCH_LIST_START;
    for (unsigned part = 0; part < 2; ++part) {
        const unsigned start = part * PATCH_SPLIT;
        const unsigned length = part ? PATCHED_LENGTH - PATCH_SPLIT : PATCH_SPLIT;
        for (unsigned c = 1; c <= length; ++c) {
            uint8_t *byte = &party[P_ID + start + c - 1];
            if (*byte != NO_DATA) continue;
            *byte = TERMINATOR;
            if (out < GEN2_PATCH_LENGTH) patch[out++] = (uint8_t)c;
        }
        if (out < GEN2_PATCH_LENGTH) patch[out++] = TERMINATOR;
    }
}

/* The mail block with its authors' records' $FE put back. */
static bool mail_unpatched(const struct Gen2Blocks *blocks, uint8_t *mail)
{
    memcpy(mail, blocks->mail, GEN2_MAIL_LENGTH);
    for (unsigned i = M_PATCH; i < GEN2_MAIL_LENGTH; ++i) {
        const uint8_t c = blocks->mail[i];
        if (c == TERMINATOR) return true;
        if (!c || c > META_LENGTH * PARTY_SLOTS) return false;
        mail[M_META + c - 1] = NO_DATA;
    }
    return false;
}

static void mail_patched(uint8_t *mail)
{
    memset(mail + M_PATCH, 0, GEN2_MAIL_LENGTH - M_PATCH);
    unsigned out = M_PATCH;
    for (unsigned c = 1; c <= META_LENGTH * PARTY_SLOTS; ++c) {
        uint8_t *byte = &mail[M_META + c - 1];
        if (*byte != NO_DATA) continue;
        *byte = TERMINATOR;
        mail[out++] = (uint8_t)c;
    }
    mail[out] = TERMINATOR;
}

static void copy_slot(uint8_t *to, const uint8_t *from, unsigned base, unsigned size, unsigned to_slot, unsigned from_slot)
{
    memmove(to + base + size * to_slot, from + base + size * from_slot, size);
}

static bool party_valid(const uint8_t *party, unsigned slot)
{
    const unsigned count = party[P_COUNT];
    return count >= 1 && count <= PARTY_SLOTS && slot < count && party[P_SPECIES + count] == TERMINATOR;
}

bool gen2TradeAfter(const struct Gen2Blocks *self, const struct Gen2Blocks *other, unsigned give, unsigned take,
                    struct Gen2Blocks *after)
{
    uint8_t ot_party[GEN2_PARTY_LENGTH];
    uint8_t ot_mail[GEN2_MAIL_LENGTH];
    uint8_t *me = after->party;
    uint8_t *my_mail = after->mail;
    if (!party_unpatched(self, me) || !party_unpatched(other, ot_party) || !mail_unpatched(self, my_mail) ||
        !mail_unpatched(other, ot_mail) || !party_valid(me, give) || !party_valid(ot_party, take))
        return false;
    const unsigned count = me[P_COUNT];

    /* LinkTrade: sPartyMail's slots after the traded one move up (the last stays as it was), then the other's mail as received goes
       to the party's last slot. The received copy is the other's message with $21 for $FE, which goes out as it came. */
    for (unsigned slot = give + 1; slot < PARTY_SLOTS; ++slot) {
        copy_slot(my_mail, my_mail, M_MSGS, MSG_LENGTH, slot - 1, slot);
        copy_slot(my_mail, my_mail, M_META, META_LENGTH, slot - 1, slot);
    }
    copy_slot(my_mail, ot_mail, M_MSGS, MSG_LENGTH, count - 1, take);
    copy_slot(my_mail, ot_mail, M_META, META_LENGTH, count - 1, take);

    /* RemoveMonFromPartyOrBox: the species list closes up through its $FF; the last of six slots only has its OT name ended,
       any other has the slots after it moved up (the sixth stays as it was). */
    for (unsigned at = P_SPECIES + give;; ++at) {
        me[at] = me[at + 1];
        if (me[at] == TERMINATOR) break;
        if (at + 1 == P_SPECIES + PARTY_SLOTS) return false;
    }
    if (give == PARTY_SLOTS - 1) {
        me[P_OTS + NAME_LENGTH * give] = TERMINATOR;
    } else {
        for (unsigned slot = give + 1; slot < PARTY_SLOTS; ++slot) {
            copy_slot(me, me, P_OTS, NAME_LENGTH, slot - 1, slot);
            copy_slot(me, me, P_MONS, MON_LENGTH, slot - 1, slot);
            copy_slot(me, me, P_NICKS, NAME_LENGTH, slot - 1, slot);
        }
    }

    /* AddTempmonToParty: the other's Pokémon goes last, as received; one that is not an egg starts at the base happiness. */
    const uint8_t species = ot_party[P_SPECIES + take];
    me[P_SPECIES + count - 1] = species;
    me[P_SPECIES + count] = TERMINATOR;
    copy_slot(me, ot_party, P_MONS, MON_LENGTH, count - 1, take);
    copy_slot(me, ot_party, P_OTS, NAME_LENGTH, count - 1, take);
    copy_slot(me, ot_party, P_NICKS, NAME_LENGTH, count - 1, take);
    if (species != EGG) me[P_MONS + MON_LENGTH * (count - 1) + MON_HAPPINESS] = BASE_HAPPINESS;

    party_patched(me, after->patch);
    mail_patched(my_mail);
    memcpy(after->rn, self->rn, GEN2_RN_LENGTH);
    return true;
}

/* evolution_ids.bin of the web client: the species that evolve when traded, the item they must hold (0 for none). */
static const struct {
    uint8_t species, item;
} kTradeEvolutions[] = {
    {61, 0x52},  /* Poliwhirl, King's Rock */
    {64, 0},     /* Kadabra */
    {67, 0},     /* Machoke */
    {75, 0},     /* Graveler */
    {79, 0x52},  /* Slowpoke, King's Rock */
    {93, 0},     /* Haunter */
    {95, 0x8F},  /* Onix, Metal Coat */
    {117, 0x97}, /* Seadra, Dragon Scale */
    {123, 0x8F}, /* Scyther, Metal Coat */
    {137, 0xAC}, /* Porygon, Up-Grade */
};

/* The web client's SPECIAL_MONS: Lugia, Moltres, Zapdos, Articuno. */
static const uint8_t kSpecial[] = {249, 146, 145, 144};

static const char *received_needs_exchange(const uint8_t *party, const uint8_t *mail, unsigned slot)
{
    const uint8_t *mon = party + P_MONS + MON_LENGTH * slot;
    if (party[P_SPECIES + slot] != EGG && mon[1] != EVERSTONE) {
        for (size_t i = 0; i < sizeof(kTradeEvolutions) / sizeof(kTradeEvolutions[0]); ++i) {
            if (kTradeEvolutions[i].species == mon[0] && (!kTradeEvolutions[i].item || kTradeEvolutions[i].item == mon[1]))
                return "a traded Pokémon evolves";
        }
    }
    for (size_t i = 0; i < sizeof(kSpecial); ++i) {
        if (kSpecial[i] == mon[0]) return "a traded Pokémon is Lugia, Articuno, Zapdos or Moltres";
    }
    /* LinkTrade: after a trade of either, the check-byte sync repeats until both cartridges send the same one, so the syncs do not
       show the picks reliably */
    if (mon[0] == MEW || mon[0] == CELEBI || party[P_SPECIES + slot] == MEW || party[P_SPECIES + slot] == CELEBI)
        return "a traded Pokémon is Mew or Celebi";
    /* ParseMailLanguage: "E" then "F", "G", "I" or "S" */
    const uint8_t *nationality = mail + M_META + META_LENGTH * slot + META_NATIONALITY;
    if (nationality[0] == 0x84 && (nationality[1] == 0x85 || nationality[1] == 0x86 || nationality[1] == 0x88 || nationality[1] == 0x92))
        return "a traded Pokémon's mail is in French, German, Italian or Spanish";
    return NULL;
}

const char *gen2TradeNeedsExchange(const struct Gen2Blocks *self, const struct Gen2Blocks *other, unsigned give, unsigned take)
{
    uint8_t party[GEN2_PARTY_LENGTH];
    if (!party_unpatched(other, party) || !party_valid(party, take)) return "the other party is not as expected";
    const char *why = received_needs_exchange(party, other->mail, take);
    if (why) return why;
    if (!party_unpatched(self, party) || !party_valid(party, give)) return "this party is not as expected";
    return received_needs_exchange(party, self->mail, give);
}

bool gen2BlocksMatch(const struct Gen2Blocks *a, const struct Gen2Blocks *b)
{
    return !memcmp(a->party, b->party, GEN2_PARTY_LENGTH) && !memcmp(a->patch, b->patch, GEN2_PATCH_LENGTH) &&
           !memcmp(a->mail, b->mail, GEN2_MAIL_LENGTH);
}

void gen2SyncsReset(struct Gen2Syncs *syncs)
{
    memset(syncs, 0, sizeof(*syncs));
    syncs->gap = true;
}

void gen2SyncsFeed(struct Gen2Syncs *syncs, uint8_t byte)
{
    if (byte == 0x00) {
        syncs->gap = true;
        return;
    }
    if ((byte & 0xF0) != 0x70) return;
    const uint8_t action = byte & 0x0F;
    if (!syncs->gap && syncs->count && syncs->action[syncs->count - 1] == action) return;
    syncs->gap = false;
    if (syncs->count == GEN2_SYNCS_KEPT) {
        memmove(syncs->action, syncs->action + 1, GEN2_SYNCS_KEPT - 1);
        --syncs->count;
    }
    syncs->action[syncs->count++] = action;
}

int gen2SyncsTraded(const struct Gen2Syncs *syncs, uint8_t *check)
{
    if (syncs->count < 5) return -1;
    const uint8_t *a = syncs->action + syncs->count - 5;
    if (a[0] > 5 || a[1] != 2 || a[2] > 2 || a[3] != 5 || a[4] != 6) return -1;
    *check = a[2];
    return a[0];
}

bool gen2SyncsCurrent(const struct Gen2Syncs *syncs, uint8_t *action)
{
    if (syncs->gap || !syncs->count) return false;
    *action = syncs->action[syncs->count - 1];
    return true;
}

bool gen2SyncsLast(const struct Gen2Syncs *syncs, uint8_t *action)
{
    if (!syncs->count) return false;
    *action = syncs->action[syncs->count - 1];
    return true;
}
