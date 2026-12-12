/* The link port behind a GB-Link: this board in a GB-Link's expansion socket (or wired to one), the Game Boy on the GB-Link's port
 * and the two boards talking over the UART in the GB-Link's own frames ('G' 'B', channel, length, payload), as the Switch bridge
 * does with the GB-Link's wireless adapter mode (common/pico_link.h). linkport.c hands each of its calls here once gblink_port_use
 * has been called, so the wrapper runs as it does on this board's own link port.
 *
 * The GB-Link runs its Game Boy mode with its port at 5 V. While the wrapper answers the cartridge's own offer at a receptionist
 * (linkport_answer) the GB-Link is in its passive mode, which answers each byte the cartridge clocks with the next byte this board
 * queued, or with its idle byte when none is, and reports the cartridge's byte only for the first kind. An offer answered 01 makes the
 * cartridge the slave (linkport.h), and from then on, until linkport_release, the GB-Link is in its active mode and clocks each byte of
 * linkport_exchange. An offer answered 02 makes it player 1, the master for the whole session: the GB-Link stays passive and the
 * player-1 task answers it through gblink_port_slave_*. The GB-Link cannot tell its port's voltage, so the port is taken as a Game
 * Boy's (LINKPORT_POWER_UNKNOWN). */
#ifndef GBLINK_PORT_H
#define GBLINK_PORT_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "linkport.h"

/* The link port is the GB-Link's, on these pins (this board's TX to the GB-Link's GP9, its RX from GP8). Before linkport_init. */
void gblink_port_use(int tx_gpio, int rx_gpio);
bool gblink_port_used(void);

esp_err_t gblink_port_init(void);
bool gblink_port_enabled(void);
enum linkport_power gblink_port_power(uint32_t *millivolts);
uint8_t gblink_port_exchange(uint8_t out);
void gblink_port_release(void);
void gblink_port_answer(int byte);
bool gblink_port_answer_taken(uint8_t *in);

/* Player 1 (player1.h). The GB-Link loads the reply to each exchange when the exchange before it is over, so a reply goes out only if it
 * was queued before then: replies are queued ahead, and each exchange reported comes with the byte it went out with. An exchange that
 * found nothing queued is answered FE, the cartridge's "no data", and is not reported. Only the player-1 task calls these between
 * gblink_port_slave_start and gblink_port_slave_stop, and the GB-Link stays passive throughout. */
void gblink_port_slave_start(void);
void gblink_port_slave_stop(void);
/* Reads what the GB-Link sent, waiting up to `wait` for it; true if an exchange is there to take. */
bool gblink_port_slave_wait(TickType_t wait);
/* Bytes queued whose exchange is not reported yet: the session's replies, and an answer from before the session. */
unsigned gblink_port_slave_ahead(void);
void gblink_port_slave_queue(uint8_t byte);
/* The next exchange, oldest first: the cartridge's byte, the byte it was answered with, and whether that was a reply of the session's
 * (false: an answer from before it). */
bool gblink_port_slave_take(uint8_t *in, uint8_t *sent, bool *reply);
/* Exchanges lost because nobody took them in time. */
uint32_t gblink_port_slave_lost(void);

/* The board goes back to the Switch bridge: the GB-Link's port back to 3.3 V, for a GBA, and nothing answered. */
void gblink_port_leave(void);

#endif
