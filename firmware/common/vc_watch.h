#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Pin 1 picks the 3DS mode at power-up, but a board in a GB-Link's expansion socket (or wired to its UART) cannot read it, and some
   Game Boys and cables leave it unpowered on the board's own link port. So with the 3DS key stored, the Switch bridge also looks for
   a 3DS's Game Boy Virtual Console Pokemon room while it waits, until a GBA makes the wireless adapter's handshake (or pin 1 shows a
   GBA game's 3.3 V), and on hearing one restarts into the 3DS mode (board_mode_restart_for_3ds_room). A room it went to the 3DS mode
   for once is not gone to again until the board powers up afresh, so a 3DS that stays in its room does not keep a GBA game from the
   Switch. */

/* From the radio's sniffer: a management frame, header on, without its FCS. Only looks while the bridge looks for a 3DS. */
void vc_watch_frame(const uint8_t *frame, size_t length);

/* From the bridge while it waits for the GBA to look for a group (`idle`): whether it looks for a 3DS's room now, which wants the
   channels 1, 6 and 11 in turn. Restarts the board once one is heard. */
bool vc_watch_poll(bool idle);
