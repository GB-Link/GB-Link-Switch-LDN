/* Copyright 2026 Gr3nSkyDragon. Licensed under GPLv3 or any later version.
 *
 * A Game Boy link port wired straight to this board's GPIOs, with no GB-Link (Pico) between: firmware 1.9 on (the VC-Adapter board build), CONFIG_UDS_LINK_PORT.
 * The board does here what the Pico's SPI did in Game Boy mode: it is the clock master and shifts one byte at a time, MSB first, the
 * clock idle high, each bit put out on the falling edge and read before the rising one, fast as the Pico does (262144 Hz unless
 * menuconfig says otherwise; linkport.c says why not a Game Boy's own 8192 Hz). The cartridge, in a GBA (in its GB/GBC mode), a GBC or
 * a Game Boy, is the slave.
 *
 * The port's signals are 5 V in GB/GBC mode (3.3 V for a GBA game); this chip's pins are 3.3 V only. A level shifter goes between, its
 * high side powered from the port's own VCC (pin 1) so that it follows the console. Between bytes the pins are open drain (the
 * shifter's pull-ups make the high level), so a cartridge that drives the clock itself never fights a driven high; during a byte they
 * are driven both ways, as the Pico drives them, for crisp edges through the shifter. SI and SO
 * are this board's, as in the GB-Link's notation (its SI takes the console's SO). SD is wired for the shared pinout but unused. See
 * the README's "GBA link port" for the wiring.
 *
 * Optional: the port's VCC through a 1:2 divider to an ADC pin tells whether a console is there and in which mode.
 */
#ifndef UDS_LINKPORT_H
#define UDS_LINKPORT_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/* Sets up the pins (and the sense pin's ADC). ESP_ERR_NOT_SUPPORTED when CONFIG_UDS_LINK_PORT is off. */
esp_err_t linkport_init(void);

/* The port is set up: the wrapper may clock it. */
bool linkport_enabled(void);

enum linkport_power {
    LINKPORT_POWER_UNKNOWN, /* no sense pin: assumed on, in GB/GBC mode */
    LINKPORT_POWER_OFF,     /* nothing on the port, or the console is off */
    LINKPORT_POWER_GBA,     /* about 3.3 V: a GBA running a GBA game; Game Boy link traffic means nothing to it */
    LINKPORT_POWER_GB,      /* about 5 V: a GBA in GB/GBC mode, a GBC or a Game Boy */
};

/* The port's VCC, read now (a few tens of microseconds). `millivolts` (may be NULL) gets the reading at the port, 0 without a sense
 * pin. */
enum linkport_power linkport_power(uint32_t *millivolts);

/* GB-Link merge: a port with no power on pin 1 is taken as one with a Game Boy on it (LINKPORT_POWER_UNKNOWN): some Game Boys and
 * cables leave pin 1 unpowered, and the board knows a Game Boy is there some other way (board_mode_for_3ds_room). */
void linkport_assume_power(bool on);

/* Watches the clock line for a little more than one bit at 8192 Hz (125 us): true if it went low, which this board did not do, so the
 * other side is clocking a byte of its own (or the line is stuck low: no console, or one switched off). */
bool linkport_clock_busy(void);

/* One transfer with this board as the master: `out` is shifted out while the byte the other side shifts back comes in. Takes 16 half
 * periods (about 31 us at 262144 Hz) with interrupts held off on this core. Nobody on the other end reads as FF (the lines idle high). */
uint8_t linkport_exchange(uint8_t out);

/* Lets go of the clock and the data line (both idle high), and stops answering (linkport_answer, linkport_slave_start). */
void linkport_release(void);

/* GB-Link merge: this board as the slave. A Pokemon cartridge looking for a partner at a Cable Club receptionist is ready to be the slave
 * for only some twenty microseconds a frame, too short for a byte from linkport_exchange; once a frame it also offers itself as the
 * master and clocks one byte of its own (01) at 8192 Hz. linkport_answer(0x01) shifts 01 back on that clock, and an offer answered
 * with 01 makes the offering side the slave (pret home/serial.asm, Serial: the byte received while no connection is established
 * becomes hSerialConnectionStatus, and 01 is USING_EXTERNAL_CLOCK). Done in an interrupt on the clock's falling edge, until
 * linkport_answer(-1) or linkport_release; linkport_exchange's own edges are not answered. */
void linkport_answer(int byte);

/* True once for each byte answered since the last call, with the byte the other side clocked. */
bool linkport_answer_taken(uint8_t *in);

/* GB-Link merge: this board as the slave for a whole session, the cartridge being player 1. The cartridge clocks every byte at its own
 * pace (inside a block one after the other, about 1.3 ms apart), and each is answered with the reply set for it after the byte before
 * (linkport_slave_reply), or with FE (no data) when none was set in time. The interrupt linkport_answer uses does it, one bit on each
 * falling edge, in place of linkport_answer until linkport_slave_stop. `done` is called from the interrupt after each byte, at its last
 * falling edge, to wake the task that sets the next reply. */
void linkport_slave_start(void (*done)(void *context), void *context);
void linkport_slave_stop(void);

/* The reply for the exchange that comes once `after` exchanges are over (the number linkport_slave_take has given so far). A reply set
 * too late, with another exchange already over, is not used: that exchange gets FE. */
void linkport_slave_reply(uint8_t byte, uint32_t after);

/* The next exchange, oldest first: the byte the other side clocked, the byte this board answered, and whether that was the reply set for
 * it (false: FE, none was). False when there is none. */
bool linkport_slave_take(uint8_t *in, uint8_t *sent, bool *set);

/* Exchanges lost because nobody took them in time (the queue of them was full). */
uint32_t linkport_slave_lost(void);

/* Bytes that did not go bit for bit: an edge was missed, or a bit of ours went out after the other side read it. */
uint32_t linkport_slave_broken(void);

/* Since the last call: the shortest and longest time between two falling edges of a byte, and the shortest from one byte's last falling
 * edge to the next byte's first, in microseconds as the interrupt saw them (0: none). */
void linkport_slave_edges(uint32_t *bit_min_us, uint32_t *bit_max_us, uint32_t *gap_min_us);

#endif
