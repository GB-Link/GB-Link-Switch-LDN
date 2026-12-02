#pragma once
#include <stdbool.h>
#include <stdint.h>

/* This board as a GB-Link for a client on USB (gblink-pokemon-web, gb-tetris-web and the other
   GB-Link clients). They speak the GB-Link's serial frames on the console: 'G' 'B', a channel
   (0 command, 1 data, 2 status), a little-endian length and the payload. No text command
   starts with 'G', and a binary frame from the Switch page starts with the count of bytes to
   its first zero, which its request id puts within the first six. So the first byte tells. */

/* One console byte, from a mode's console reader: true when it belongs to a GB-Link frame.
   `line_start`: no part of a line or binary frame has come before it. */
bool gbl_feed(uint8_t byte, bool line_start);

/* From the LDN and UDS loops: answers the commands every mode answers (firmware info,
   voltage, LED, timing). When a client selects the Game Boy mode, `release` frees the link
   port and the board runs as a GB-Link in its Game Boy mode from then on. */
void gbl_service(void (*release)(void));

/* LDN_MODE GB, from a text console: the same as a client selecting the Game Boy mode. */
void gbl_request_gb(void);

/* This board as a GB-Link in its Game Boy mode, clocking the Game Boy on its link port.
   Never returns: another mode is reached by restarting into it. */
void gbl_mode_run(void) __attribute__((noreturn));
/* The same, started at power-up when a restart asked for it: the console and the link port are
   set up first. */
void gbl_mode_boot(void) __attribute__((noreturn));
