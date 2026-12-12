/* The cartridge as player 1. A board that joins a 3DS's room makes its cartridge player 1, as a 3DS that joins is (gbwrap.c decides at
 * the receptionist): the cartridge clocks every byte and this board answers as the slave (linkport_slave_start). The 3DS wire
 * (uds-wire.h) was written for exactly that, a permanent slave whose reply to each exchange is decided before the cartridge clocks it.
 * Behind a GB-Link the replies go to its passive mode, which must have each one before the exchange ahead of it is over
 * (gblink_port.h): they are decided ahead on a copy of the wire (udsWireCopy), and the wire is told which one each exchange got.
 *
 * Inside a block the cartridge clocks a byte about every 1.2 ms and does not wait, so the reply to the next one has to be ready in the
 * 0.2 ms or so between them. A task of the highest priority runs the wire and nothing else, woken by the link port after each byte, and
 * the wrapper's task (which does the radio, the session and the log) hands it the session's units through two queues. */
#ifndef PLAYER1_H
#define PLAYER1_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct UDSWire;

/* Creates the task (once). */
void player1_init(void);

/* Hands `wire` to the task, which runs it until player1_stop: nobody else may touch it meanwhile. Once the session is up the wire is
 * told the receptionist's handshake and the sync the cartridge made with the board (`sync`, 60 or 61), as gbwrap.c's
 * cart_first_replay does for a cartridge the board clocks. `start_ms` is the wrapper's time origin (esp_timer milliseconds). */
void player1_start(struct UDSWire *wire, uint8_t sync, uint32_t start_ms);
void player1_stop(void);
bool player1_running(void);

/* The wrapper's task, every pass: whether the session may carry units (the wire's port is ready), the 3DS's units in, and ours out. */
void player1_set_ready(bool ready);
bool player1_put(uint8_t unit); /* false: no room now, offer it again later */
bool player1_peek(uint8_t *unit);
void player1_drop(void);

/* The next line the wire traced, false when there is none (the task never writes to the console: a write would hold it). */
bool player1_trace(char *line, size_t size);

/* The cartridge offers itself at a receptionist again (three of its own 01, a frame or more apart): its link is over. */
bool player1_restarted(void);

/* Milliseconds since the cartridge last clocked a byte. */
uint32_t player1_quiet_ms(void);

struct player1_counts {
    uint32_t exchanges;  /* bytes the cartridge clocked */
    uint32_t late;       /* answered FE because the reply was not ready in time (behind a GB-Link: nothing queued) */
    uint32_t mismatched; /* answered with a reply the wire had since changed (other than FE; behind a GB-Link: any) */
    uint32_t lost;       /* exchanges the task did not take in time (behind a GB-Link: also those it answered unreported) */
    uint32_t broken;     /* bytes that did not go bit for bit (linkport_slave_broken) */
    uint32_t bit_min_us, bit_max_us, gap_min_us; /* linkport_slave_edges, since the last call */
};
void player1_counts(struct player1_counts *counts);

#endif
