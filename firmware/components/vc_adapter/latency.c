/* Diagnostic (to be removed): latency.h. */
#include "latency.h"

#include <stdio.h>

struct lat_stats g_lat;

static const char *const kNames[LAT_STEPS] = {
    [LAT_PASS] = "task pass",   [LAT_RX_CALLBACK] = "rx callback", [LAT_RING] = "rx ring",   [LAT_DECRYPT] = "decrypt",
    [LAT_RECEIVE] = "receive",  [LAT_ENCRYPT] = "encrypt",         [LAT_SEND] = "send",      [LAT_TX_CALL] = "tx call",
    [LAT_TX_DONE] = "tx done",  [LAT_ACK] = "unit acked",          [LAT_WAIT] = "unit wait", [LAT_EXCHANGE] = "exchange",
    [LAT_STEP] = "block step",
};

/* The top of bucket `b` in microseconds (the last has none: twice the one before, for the percentiles). */
static uint32_t bucket_top_us(unsigned b)
{
    return 125u << b;
}

void lat_add(enum lat_step step, uint32_t us)
{
    struct lat_hist *h = &g_lat.step[step];
    if (!h->n || us < h->min_us) h->min_us = us;
    if (us > h->max_us) h->max_us = us;
    h->sum_us += us;
    ++h->n;
    unsigned b = 0;
    while (b < LAT_BUCKETS - 1 && us >= bucket_top_us(b)) ++b;
    if (h->bucket[b] < UINT16_MAX) ++h->bucket[b];
}

/* Milliseconds with two decimals (no floating point in this printf). */
static const char *ms(char *out, uint32_t us)
{
    snprintf(out, 12, "%lu.%02lu", (unsigned long)(us / 1000), (unsigned long)(us % 1000 / 10));
    return out;
}

static uint32_t percentile_top_us(const struct lat_hist *h, unsigned percent)
{
    const uint32_t want = (h->n * percent + 99) / 100;
    uint32_t seen = 0;
    for (unsigned b = 0; b < LAT_BUCKETS; ++b) {
        seen += h->bucket[b];
        if (seen >= want) return b < LAT_BUCKETS - 1 ? bucket_top_us(b) : h->max_us; /* the last bucket has no top */
    }
    return h->max_us;
}

int lat_format(enum lat_step step, const struct lat_hist *h, char *out, size_t size)
{
    char a[12], b[12], c[12], d[12], e[12];
    int length = snprintf(out, size, "%-11s n %4lu  min %s  avg %s  med <%s  90%% <%s  max %s ms  [", kNames[step], (unsigned long)h->n,
                          ms(a, h->min_us), ms(b, h->n ? (uint32_t)(h->sum_us / h->n) : 0), ms(c, percentile_top_us(h, 50)),
                          ms(d, percentile_top_us(h, 90)), ms(e, h->max_us));
    for (unsigned i = 0; i < LAT_BUCKETS && length > 0 && (size_t)length < size; ++i) {
        length += snprintf(out + length, size - (size_t)length, i ? " %u" : "%u", h->bucket[i]);
    }
    if (length > 0 && (size_t)length < size) length += snprintf(out + length, size - (size_t)length, "]");
    return length;
}
