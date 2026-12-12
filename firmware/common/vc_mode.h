#pragma once
#include <stdbool.h>
#include <stddef.h>

/* The Game Boy and 3DS Virtual Console mode: a Game Boy or Game Boy Color game on the link
   port (pin 1 at 5 V at power-up), or on a GB-Link's when the Switch mode heard a 3DS's room
   (vc_watch.h), trades with the Virtual Console release of the Pokemon games on a 3DS.
   VC-Adapter's 3DS side (components/vc_adapter) does the work: this file starts it and keeps
   the console. */

/* The firmware has the mode: the board's link port is built in (CONFIG_UDS_LINK_PORT). */
bool vc_mode_supported(void);
/* Never returns. */
void vc_mode_run(void) __attribute__((noreturn));
/* For the other modes, once the board is not in this one until it restarts: this mode's static data goes to the heap, but for its
   first `keep` bytes, returned for the caller (NULL when there is no such block, or it is smaller). */
void *vc_mode_lend_ram(size_t keep);
