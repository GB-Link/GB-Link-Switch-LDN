/* Copyright 2026 Gr3nSkyDragon. Licensed under GPLv3 or any later version.
 *
 * The 802.11 side: a station interface that is never connected, started with the MAC of the
 * emulated 3DS so the hardware acknowledges unicast frames addressed to it, plus promiscuous
 * capture and raw injection. Everything above the MPDU (CCMP, the UDS handshake) is Azahar's job.
 */
#ifndef UDS_RADIO_H
#define UDS_RADIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint32_t rx_seen;      /* frames the radio delivered to the capture callback */
    uint32_t rx_forwarded; /* frames queued for the host */
    uint32_t rx_dropped;   /* frames that passed the filter but did not fit the queue */
    uint32_t tx_ok;
    uint32_t tx_failed;
    uint32_t beacons_sent;
    uint32_t usb_dropped;
    uint32_t tx_unicast;   /* unicast frames sent (each expects a link-layer ACK) */
    uint32_t acks_rx;      /* link-layer ACKs heard that were addressed to our MAC */
} uds_stats_t;

/* Called from the Wi-Fi task with a device-to-host event (UDS_EVT_RX, UDS_EVT_TXDONE): it must
 * only queue. */
typedef bool (*uds_event_sink_t)(uint8_t type, const uint8_t *payload, size_t length);

esp_err_t radio_init(uds_event_sink_t sink);
/* `mac` is the emulated 3DS address. With `decoy_hw_mac` the radio hardware owns a different
 * address instead, so frames sent to `mac` are treated as sniffed traffic (experiment: the
 * hardware then does not acknowledge them). */
esp_err_t radio_start(uint8_t channel, const uint8_t mac[6], bool decoy_hw_mac);
esp_err_t radio_stop(void);
esp_err_t radio_set_channel(uint8_t channel);
/* Sends a frame as it is, at the one rate every frame goes at (radio.c: TX_RATE). */
esp_err_t radio_tx(const uint8_t *mpdu, size_t length);
/* Installs the periodic beacon template (an empty one clears it). */
esp_err_t radio_set_beacon(const uint8_t *mpdu, size_t length);
/* GB-Link merge: holds the beacon back (while the radio is away from the network's channel for a moment), or lets it go again. */
void radio_hold_beacon(bool hold);
void radio_set_watch(const uint8_t mac[6]);
void radio_get_stats(uds_stats_t *stats);

/* Diagnostic (to be removed): data frames sent since the last call, from esp_wifi_80211_tx to the driver's tx-done report. */
typedef struct {
    uint32_t done;        /* reported done */
    uint32_t acked;       /* of those, reported sent well (a unicast frame: acknowledged by the receiver) */
    uint32_t average_us;  /* from esp_wifi_80211_tx to the report */
    uint32_t max_us;
    uint32_t call_max_us; /* the longest esp_wifi_80211_tx call itself */
    uint32_t unmatched;   /* reports for no frame we timed */
    uint32_t retries_heard; /* data frames captured with the retry bit set, from anyone */
} radio_tx_timing_t;
void radio_take_tx_timing(radio_tx_timing_t *timing);
/* Diagnostic (to be removed): data frames heard since the last call by the radio's rate code (rx_ctrl.rate: 802.11b 0-3 long
 * preamble, 5-7 short; 802.11g's L-SIG rate 8-15). */
#define RADIO_RATE_CODES 32
void radio_take_rates(uint32_t counts[RADIO_RATE_CODES]);
void radio_note_usb_dropped(void);
/* For the screen: started (by the host or the wrapper) and on which channel. */
bool radio_running(void);
uint8_t radio_channel(void);

#endif
