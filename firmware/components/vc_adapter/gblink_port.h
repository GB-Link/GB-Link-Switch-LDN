/* The link port behind a GB-Link: this board in a GB-Link's expansion socket (or wired to one), the Game Boy on the GB-Link's port
 * and the two boards talking over the UART in the GB-Link's own frames ('G' 'B', channel, length, payload), as the Switch bridge
 * does with the GB-Link's wireless adapter mode (common/pico_link.h). linkport.c hands each of its calls here once gblink_port_use
 * has been called, so the wrapper runs as it does on this board's own link port.
 *
 * The GB-Link runs its Game Boy mode with its port at 5 V. While the wrapper answers the cartridge's own offer at a receptionist
 * (linkport_answer) the GB-Link is in its passive mode, which answers what this board queued, a byte at a time, and the line's idle
 * level (FF, nobody there) to anything else. An offer answered 01 makes the cartridge the slave (linkport.h), and from then on, until
 * linkport_release, the GB-Link is in its active mode and clocks each byte of linkport_exchange. The passive mode reports only the
 * bytes that answer queued ones, so the cartridge cannot be player 1 here: it is always player 2. The GB-Link cannot tell its port's
 * voltage, so the port is taken as a Game Boy's (LINKPORT_POWER_UNKNOWN). */
#ifndef GBLINK_PORT_H
#define GBLINK_PORT_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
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

/* The board goes back to the Switch bridge: the GB-Link's port back to 3.3 V, for a GBA, and nothing answered. */
void gblink_port_leave(void);

#endif
