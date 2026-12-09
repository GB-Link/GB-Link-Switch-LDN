/* Diagnostic (to be removed): where the time goes between two boards' cartridges. Each step of a unit's way from one cartridge to
 * the other is timed into a histogram, and gbwrap.c sums up each of the board cable's blocks (from the cartridge's first stored byte
 * to its no-data byte) when it is over. */
#ifndef LATENCY_H
#define LATENCY_H

#include <stddef.h>
#include <stdint.h>

enum lat_step {
    LAT_PASS,        /* the wrapper task: from the start of one pass to the next */
    LAT_RX_CALLBACK, /* a data frame: from the radio's receive time to the capture callback, over the least seen since the start */
    LAT_RING,        /* a session frame: from the capture callback to the wrapper task taking it */
    LAT_DECRYPT,     /* opening a data frame */
    LAT_RECEIVE,     /* the session taking a frame, from the task taking it: decrypting, and the ack it sends at once */
    LAT_ENCRYPT,     /* sealing a data frame */
    LAT_SEND,        /* the session sending a frame: building and sealing it, and handing it to the radio */
    LAT_TX_CALL,     /* esp_wifi_80211_tx itself, for a data frame */
    LAT_TX_DONE,     /* a data frame, from esp_wifi_80211_tx to the driver's tx-done report */
    LAT_ACK,         /* a unit, from its flush to the other board's ack of it coming in */
    LAT_WAIT,        /* in a block: a unit of the other's, from coming in to being given to the cartridge */
    LAT_EXCHANGE,    /* the cartridge's exchange */
    LAT_STEP,        /* in a block: from one exchange to the next */
    LAT_STEPS
};

#define LAT_BUCKETS 12 /* below 0.125 ms, then each twice as wide as the one before, up to 128 ms; the last is longer */

struct lat_hist {
    uint32_t n, min_us, max_us;
    uint64_t sum_us;
    uint16_t bucket[LAT_BUCKETS];
};

struct lat_stats {
    struct lat_hist step[LAT_STEPS];
};

/* Written from the wrapper task and the Wi-Fi task, without a lock: a sample torn by the other task is a diagnostic's loss. */
extern struct lat_stats g_lat;

void lat_add(enum lat_step step, uint32_t us);
/* One line: the step's name, its count, least, average, median and 90th percentile (each the top of its bucket), most, and the
 * buckets' counts. */
int lat_format(enum lat_step step, const struct lat_hist *hist, char *out, size_t size);

#endif
