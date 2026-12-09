/* The host's side of a UDS network: what a 3DS's NWM service does for a game that hosts. The board beacons a network, takes a
 * 3DS's join (authentication, association, EAPoL-Start) and gives it a node id, and carries the Pia session's frames on UDS data
 * channel 243.
 *
 * Ported from PokeUDS (Gr3nSkyDragon, AGPL-3.0): pokeuds/uds/station.py (the host's side), beacon.py and data.py, whose formats
 * come from Citra/Azahar's NWM emulation and retail captures, and whose hosting has traded with retail 3DS joiners. One network at
 * a time, with room for the host and one joiner. */
#ifndef UDS_HOST_H
#define UDS_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UDS_HOST_APP_DATA 16

struct uds_host_hooks {
    void (*transmit)(const uint8_t *frame, size_t size);                   /* a frame for the air */
    void (*set_beacon)(const uint8_t *frame, size_t size);                 /* the beacon template (radio_set_beacon) */
    void (*joined)(void);                                                   /* a 3DS has its node id: its Pia session may start */
    void (*left)(void);                                                     /* the joined 3DS deauthenticated */
    void (*pia)(const uint8_t *payload, size_t size);                       /* a channel-243 payload from the joined 3DS */
    void (*note)(const char *text);                                         /* a line for the log */
};

struct uds_host_network {
    uint8_t mac[6];          /* the host's address, also the BSSID */
    uint8_t channel;
    uint32_t comm_id;        /* the game's (a Virtual Console title's) */
    uint16_t name[10];       /* the host's name in the node list, UTF-16 */
    const uint8_t *passphrase;
    size_t passphrase_length;
    const uint8_t *slot_key; /* the console's keyslot 0x2D normal key */
};

/* Opens the network: its beacon goes out from now on. */
void uds_host_start(const struct uds_host_network *network, const struct uds_host_hooks *hooks);
/* Closes it: no beacon, no joiner. */
void uds_host_stop(void);
bool uds_host_running(void);

/* Every frame from the radio while the network is open (a whole MPDU, without the FCS). */
void uds_host_receive(const uint8_t *frame, size_t size);

/* A Pia frame for the joined 3DS: SecureData on channel 243, sent on the air as a broadcast, as a retail Virtual Console host
 * sends all of its frames. `everyone`: addressed to every node (a hello) rather than to the joiner's. */
bool uds_host_send_pia(const uint8_t *frame, size_t size, bool everyone);

/* Forgets the joined 3DS (its session ended): the node list holds the host alone again, and another join is taken. */
void uds_host_drop(void);

/* Diagnosis (to be removed): the frame counters, as a note. */
void uds_host_note_counts(void);

/* The network's application data, which the host's Pia profile carries a value from. */
const uint8_t *uds_host_app_data(void);

/* The joiner's address (a 3DS's, or another board's: board_cable.h), once it has authenticated. */
const uint8_t *uds_host_joiner_mac(void);

#endif
