#pragma once
#include <stdbool.h>

/* What the board is doing, one mode at a time:
   - LDN: the Switch bridge (a GBA through a GB-Link or this board's own adapter, or a web
     client carrying the link).
   - UDS: a Game Boy game on the link port linked with a 3DS's Virtual Console (VC-Adapter).
   - WA: this board as a GB-Link in its wireless adapter mode, for a client on USB.
   - GB: this board as a GB-Link in its Game Boy mode, for a client on USB.
   At power-up pin 1 picks UDS (5 V) or LDN (anything else); LDN goes to UDS by itself when it
   hears a 3DS's room (board_mode_restart_for_3ds_room). A client changes it with
   LDN_MODE <name>, or a GB-Link client by selecting a GB-Link mode. A change that needs the
   board started afresh restarts it into the new mode. */
typedef enum { BOARD_MODE_LDN, BOARD_MODE_UDS, BOARD_MODE_WA, BOARD_MODE_GB } board_mode_t;

const char *board_mode_name(board_mode_t mode);
bool board_mode_parse(const char *name, board_mode_t *mode);

board_mode_t board_mode_current(void);
void board_mode_set_current(board_mode_t mode);

/* The mode a restart was asked to come back in, once: false after a power-up. */
bool board_mode_take_request(board_mode_t *mode);
/* Prints LDN_MODE_RESTART <name> and restarts the board into `mode`. */
void board_mode_restart_into(board_mode_t mode) __attribute__((noreturn));

/* The Switch mode heard a 3DS's Game Boy Virtual Console room before any GBA used the link (vc_watch.h): restarts into the 3DS mode
   with the Game Boy on this board's link port, its pin 1 maybe unpowered, or behind the GB-Link (`gblink`)
   (LDN_MODE_RESTART UDS 3DS-room [GB-Link]). After the restart board_mode_for_3ds_room and board_mode_gblink tell the mode so. */
void board_mode_restart_for_3ds_room(bool gblink) __attribute__((noreturn));
bool board_mode_for_3ds_room(void);
bool board_mode_gblink(void);
