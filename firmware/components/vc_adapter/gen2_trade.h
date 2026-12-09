/* Gen 2 Trade Center (international games): the blocks a cartridge sends after a trade, worked out from the blocks both cartridges
 * sent before it and the two picks, as the game builds them (pret pokecrystal engine/link/link.asm: LinkTrade, Gen2ToGen2LinkComms;
 * engine/pokemon/move_mon.asm: RemoveMonFromPartyOrBox, AddTempmonToParty).
 *
 * After a trade both cartridges exchange all their blocks again. Each block is the party as the trade left it, so a board that
 * has both cartridges' blocks from before can give its cartridge the other's next ones without waiting for them, as the GB-Link
 * Pokémon web client does with its buffered trades. Where the game does something this model does not (a trade evolution, a mail
 * written in another language), the cartridges exchange their blocks over the air as before. */
#ifndef GEN2_TRADE_H
#define GEN2_TRADE_H

#include <stdbool.h>
#include <stdint.h>

#define GEN2_RN_LENGTH 17     /* SERIAL_RN_PREAMBLE_LENGTH + SERIAL_RNS_LENGTH */
#define GEN2_PARTY_LENGTH 450 /* the preamble, the player, the party, three slack bytes */
#define GEN2_PATCH_LENGTH 200 /* SERIAL_PATCH_LIST_LENGTH: the preamble, then where the party had $FE */
#define GEN2_MAIL_LENGTH 390  /* wLinkPlayerMail: the preamble, six messages, their authors, where those had $FE */

/* One run of a cartridge's blocks, as it sent them (each with its preamble). */
struct Gen2Blocks {
    uint8_t rn[GEN2_RN_LENGTH];
    uint8_t party[GEN2_PARTY_LENGTH];
    uint8_t patch[GEN2_PATCH_LENGTH];
    uint8_t mail[GEN2_MAIL_LENGTH];
};

/* A run as it is sent, byte by byte: from the cartridge's first $FD (it repeats a block's first byte until it hears the other's
 * preamble, so a block may have more $FD before it than its preamble) to its $FE after the mail. A run of any other shape (a
 * Japanese game, the Colosseum, which has no mail, Gen 1) is GEN2_RUN_BAD. */
enum Gen2RunState {
    GEN2_RUN_IDLE,    /* before the run: waits for $FD */
    GEN2_RUN_READING,
    GEN2_RUN_DONE,
    GEN2_RUN_BAD,
};

struct Gen2RunReader {
    enum Gen2RunState state;
    uint8_t section;   /* 0 RN, 1 party, 2 patch list, 3 the mail's first byte (it goes twice), 4 mail, 5 the $FE after it */
    uint16_t at;       /* bytes of the section's block stored */
    uint16_t preamble; /* $FD before the section's first data byte */
};

void gen2RunReset(struct Gen2RunReader *reader);
/* Takes one byte of the run into `blocks`; returns the reader's state after it. */
enum Gen2RunState gen2RunFeed(struct Gen2RunReader *reader, struct Gen2Blocks *blocks, uint8_t byte);

/* The bytes a cartridge is given for `blocks` as the other side of a run: the preamble byte it waits to hear before each block, the
 * block, and before the mail one byte it does not store (ExchangeBytes). GEN2_FEED_LENGTH in all. */
#define GEN2_FEED_LENGTH (1 + GEN2_RN_LENGTH + 1 + GEN2_PARTY_LENGTH + 1 + GEN2_PATCH_LENGTH + 1 + GEN2_MAIL_LENGTH)
uint8_t gen2FeedByte(const struct Gen2Blocks *blocks, unsigned at);

/* The blocks the cartridge that sent `self` sends after giving its party slot `give` for the other's slot `take`. False when the
 * blocks do not hold a party those slots are in. The RN block is self's last (the game draws new ones; trades never use them).
 * `after` is neither of the others. */
bool gen2TradeAfter(const struct Gen2Blocks *self, const struct Gen2Blocks *other, unsigned give, unsigned take,
                    struct Gen2Blocks *after);

/* Why the cartridges must exchange their blocks over the air after this trade, or NULL when gen2TradeAfter gives them. The web
 * client's rules (GSCTrading.js, requiresInput): a Pokémon that evolves when traded (its species, its held item, an Everstone), and
 * Lugia, Articuno, Zapdos and Moltres. Also Mew and Celebi, after whose trade the games repeat a sync, and a traded Pokémon's mail
 * written in French, German, Italian or Spanish, whose text the games convert as it goes (european_mail.asm). */
const char *gen2TradeNeedsExchange(const struct Gen2Blocks *self, const struct Gen2Blocks *other, unsigned give, unsigned take);

/* The party, patch list and mail blocks are the same (the RN blocks differ on every run). */
bool gen2BlocksMatch(const struct Gen2Blocks *a, const struct Gen2Blocks *b);

/* A cartridge's trade-center syncs (WaitLinkTransfer: it sends $70 plus its link action, $00 between syncs): the last few actions. */
#define GEN2_SYNCS_KEPT 5
struct Gen2Syncs {
    uint8_t action[GEN2_SYNCS_KEPT];
    uint8_t count;
    bool gap; /* $00 since the last action: the next is a new sync even if it is the same */
};

void gen2SyncsReset(struct Gen2Syncs *syncs);
void gen2SyncsFeed(struct Gen2Syncs *syncs, uint8_t byte);
/* The party slot the cartridge traded, when its syncs end as a finished trade's do: the pick, the confirm (2), the check byte
 * (`check`: 1 Mew, 2 Celebi, 0 neither), then CheckLinkTimeout_Gen2's 5 and 6. -1 otherwise. */
int gen2SyncsTraded(const struct Gen2Syncs *syncs, uint8_t *check);
/* The action of the sync the cartridge is in now, if it is in one. */
bool gen2SyncsCurrent(const struct Gen2Syncs *syncs, uint8_t *action);
/* The action of its last sync, if it has synced since the reset. */
bool gen2SyncsLast(const struct Gen2Syncs *syncs, uint8_t *action);

#endif
