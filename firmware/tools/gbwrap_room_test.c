/* Host test of how the board joins 3DS rooms and leaves them (components/vc_adapter/gbwrap.c), against modelled 3DS hosts on the
   air. Build and run from the firmware directory:

       G=components/vc_adapter; cc -std=gnu17 -Wall -I tools/host_stubs -I $G -I $G/gbwrap/include tools/gbwrap_room_test.c \
          $G/gbwrap/uds-room.c $G/gbwrap/uds-session.c $G/gbwrap/uds-wire.c $G/gbwrap/uds-ccmp.c $G/gbwrap/uds-cable.c \
          $G/gbwrap/uds-clock.c $G/gbwrap/uds-pia.c $G/board_cable.c $G/gen2_trade.c $G/battle_clock.c $G/uds_battle.c \
          $G/latency.c -lcrypto -o build/host-tests/gbwrap_room_test && build/host-tests/gbwrap_room_test

   A modelled 3DS beacons its room every 100 ms on its channel and takes a joiner as a retail host does: open authentication,
   association, and the EAPoL-Logoff that admits it. It may instead refuse the association, or let the board in and send it away
   before its game sends anything (its player said no). The board runs as a page starts it (GB_START, self-paced, the generation left
   to the room) and its radio hears a room only on the channel it is tuned to. */
#include <stdio.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"

#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
static inline const char *esp_err_to_name(int e) { (void)e; return "error"; }
#define ESP_LOGE(tag, ...) ((void)0)
#define ESP_LOGW(tag, ...) ((void)0)
#define ESP_LOGI(tag, ...) ((void)0)
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) ((void)(m))
#define portEXIT_CRITICAL(m) ((void)(m))
#define configASSERT(x) ((void)(x))
#define pdPASS 1
static inline unsigned uxTaskGetStackHighWaterMark(void *t) { (void)t; return 4096; }
BaseType_t xRingbufferSendAcquire(RingbufHandle_t ring, void **item, size_t size, TickType_t wait);
BaseType_t xRingbufferSendComplete(RingbufHandle_t ring, void *item);

#ifndef GBWRAP_C
#define GBWRAP_C "../components/vc_adapter/gbwrap.c"
#endif
#include GBWRAP_C
#ifndef PART_WAIT_MS /* a gbwrap.c from before the board left a room before stopping */
#define PART_WAIT_MS 8000
static struct { bool on; } s_part;
#endif

#include <stdlib.h>
#include <string.h>

/* The clock ------------------------------------------------------------------------------------------------------------------- */

static int64_t g_us = 1000000;
int64_t esp_timer_get_time(void) { return g_us; }
static uint32_t g_random = 12345;
uint32_t esp_random(void) { return g_random = g_random * 1103515245u + 12345u; }
void esp_fill_random(void *buf, size_t len) { for (size_t i = 0; i < len; ++i) ((uint8_t *)buf)[i] = (uint8_t)esp_random(); }
static uint32_t ms_now(void) { return (uint32_t)(g_us / 1000); }

/* FreeRTOS: only the radio's ring is used (gbwrap_init is not called) --------------------------------------------------------- */

struct item { struct item *next; size_t length; uint8_t data[]; };
static struct item *g_ring_head, *g_ring_tail;
static void ring_push(const uint8_t *data, size_t length)
{
    struct item *item = malloc(sizeof(*item) + length);
    item->next = NULL;
    item->length = length;
    memcpy(item->data, data, length);
    if (g_ring_tail) g_ring_tail->next = item; else g_ring_head = item;
    g_ring_tail = item;
}
void *xRingbufferReceive(RingbufHandle_t ring, size_t *length, TickType_t wait)
{
    (void)ring; (void)wait;
    struct item *item = g_ring_head;
    if (!item) return NULL;
    g_ring_head = item->next;
    if (!g_ring_head) g_ring_tail = NULL;
    *length = item->length;
    return item->data;
}
void vRingbufferReturnItem(RingbufHandle_t ring, void *data) { (void)ring; free((uint8_t *)data - offsetof(struct item, data)); }
RingbufHandle_t xRingbufferCreate(size_t size, RingbufferType_t type) { (void)size; (void)type; return NULL; }
BaseType_t xRingbufferSendAcquire(RingbufHandle_t ring, void **item, size_t size, TickType_t wait)
{
    (void)ring; (void)item; (void)size; (void)wait;
    return pdFALSE;
}
BaseType_t xRingbufferSendComplete(RingbufHandle_t ring, void *item) { (void)ring; (void)item; return pdTRUE; }
QueueHandle_t xQueueCreate(uint32_t length, uint32_t item_size) { (void)length; (void)item_size; return NULL; }
BaseType_t xQueueSend(QueueHandle_t queue, const void *item, TickType_t wait) { (void)queue; (void)item; (void)wait; return pdTRUE; }
BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t wait) { (void)queue; (void)item; (void)wait; return pdFALSE; }
BaseType_t xTaskCreate(void (*task)(void *), const char *name, uint32_t stack, void *arg, int priority, TaskHandle_t *handle)
{
    (void)task; (void)name; (void)stack; (void)arg; (void)priority; (void)handle;
    return pdPASS;
}

/* What the board has no use for here -------------------------------------------------------------------------------------------- */

static const uint8_t kSlotKey[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xF0, 0x01};
bool keys_load(uint8_t slot, uint8_t key[16]) { (void)slot; memcpy(key, kSlotKey, 16); return true; }
bool keys_present(uint8_t slot) { (void)slot; return true; }
bool ccm_hw_install(void) { return false; }
esp_err_t linkport_init(void) { return ESP_OK; }
bool linkport_enabled(void) { return false; }
enum linkport_power linkport_power(uint32_t *millivolts) { if (millivolts) *millivolts = 0; return (enum linkport_power)0; }
bool linkport_clock_busy(void) { return false; }
uint8_t linkport_exchange(uint8_t out) { (void)out; return 0xFF; }
void linkport_release(void) {}
void linkport_answer(int byte) { (void)byte; }
bool linkport_answer_taken(uint8_t *in) { (void)in; return false; }
bool gblink_port_used(void) { return false; }
void player1_init(void) {}
void player1_start(struct UDSWire *wire, uint8_t sync, uint32_t start_ms) { (void)wire; (void)sync; (void)start_ms; }
void player1_stop(void) {}
bool player1_running(void) { return false; }
void player1_set_ready(bool ready) { (void)ready; }
bool player1_put(uint8_t unit) { (void)unit; return true; }
bool player1_peek(uint8_t *unit) { (void)unit; return false; }
void player1_drop(void) {}
bool player1_trace(char *line, size_t size) { (void)line; (void)size; return false; }
bool player1_restarted(void) { return false; }
uint32_t player1_quiet_ms(void) { return 0; }
void player1_counts(struct player1_counts *counts) { memset(counts, 0, sizeof(*counts)); }
void uds_host_start(const struct uds_host_network *network, const struct uds_host_hooks *hooks) { (void)network; (void)hooks; }
void uds_host_stop(void) {}
bool uds_host_running(void) { return false; }
void uds_host_receive(const uint8_t *frame, size_t size) { (void)frame; (void)size; }
bool uds_host_send_pia(const uint8_t *frame, size_t size, bool everyone) { (void)frame; (void)size; (void)everyone; return false; }
void uds_host_drop(void) {}
void uds_host_note_counts(void) {}
const uint8_t *uds_host_app_data(void) { static uint8_t none[64]; return none; }
const uint8_t *uds_host_joiner_mac(void) { static uint8_t none[6]; return none; }

/* The radio: the channel it is on, what it sends ----------------------------------------------------------------------------------- */

static bool g_radio_on;
static uint8_t g_channel;
static unsigned g_radio_stops;
static uint32_t g_radio_stop_ms;
static void ds_receive(const uint8_t *mpdu, size_t length);
esp_err_t radio_start(uint8_t channel, const uint8_t mac[6], bool decoy_hw_mac)
{
    (void)mac; (void)decoy_hw_mac;
    g_radio_on = true;
    g_channel = channel;
    return ESP_OK;
}
esp_err_t radio_stop(void)
{
    if (g_radio_on) {
        ++g_radio_stops;
        g_radio_stop_ms = ms_now();
    }
    g_radio_on = false;
    return ESP_OK;
}
esp_err_t radio_set_channel(uint8_t channel) { g_channel = channel; return ESP_OK; }
esp_err_t radio_tx(const uint8_t *mpdu, size_t length)
{
    if (g_radio_on) ds_receive(mpdu, length);
    return ESP_OK;
}
esp_err_t radio_set_beacon(const uint8_t *mpdu, size_t length) { (void)mpdu; (void)length; return ESP_OK; }
void radio_hold_beacon(bool hold) { (void)hold; }
void radio_set_watch(const uint8_t mac[6]) { (void)mac; }
void radio_get_stats(uds_stats_t *stats) { memset(stats, 0, sizeof(*stats)); }
void radio_take_tx_timing(radio_tx_timing_t *timing) { memset(timing, 0, sizeof(*timing)); }
void radio_take_rates(uint32_t counts[RADIO_RATE_CODES]) { memset(counts, 0, sizeof(uint32_t) * RADIO_RATE_CODES); }

/* What the board tells its host -------------------------------------------------------------------------------------------------- */

static bool g_verbose;
static uint8_t g_last_reply[2];
static unsigned g_replies;
static void host_send(uint8_t type, uint8_t seq, const uint8_t *payload, size_t length)
{
    (void)seq;
    if (type == UDS_EVT_LOG && g_verbose) printf("    [%6u ms] board: %.*s\n", ms_now(), (int)length, (const char *)payload);
    if (type == UDS_EVT_GB_REPLY && length >= 2) {
        memcpy(g_last_reply, payload, 2);
        ++g_replies;
    }
}

/* The 3DS hosts ------------------------------------------------------------------------------------------------------------------ */

enum ds_mode {
    DS_ACCEPT,        /* takes the board in and keeps it */
    DS_REFUSE_ASSOC,  /* answers the association with a refusal */
    DS_SEND_AWAY,     /* takes the board in, and sends it away 300 ms later, before its game sends a unit */
};

struct ds {
    const char *name;
    uint8_t mac[6];
    uint8_t channel;
    uint32_t comm_id, network_id;
    uint8_t id;
    uint8_t total_nodes, max_nodes;
    enum ds_mode mode;
    bool beaconing;
    uint8_t key[16];
    unsigned auths;        /* authentications the board began with it */
    unsigned admitted;     /* times it let the board in */
    unsigned deauths_heard;
    unsigned data_heard;   /* protected data frames from the board */
    uint32_t send_away_ms; /* when to send the board away (0: no) */
    uint64_t pn;
    uint16_t seq;
    uint32_t next_beacon_ms;
};

#define MAX_DS 3
static struct ds g_ds[MAX_DS];
static unsigned g_ds_count;
static uint8_t g_board_mac[6];

/* A frame the board will receive in 2 ms, if its radio is still on the 3DS's channel then */
struct pending { bool used; uint32_t due_ms; uint8_t channel; size_t length; uint8_t mpdu[300]; };
static struct pending g_pending[32];

static void air_queue(const struct ds *ds, const uint8_t *mpdu, size_t length)
{
    for (unsigned i = 0; i < sizeof(g_pending) / sizeof(g_pending[0]); ++i) {
        if (g_pending[i].used) continue;
        g_pending[i].used = true;
        g_pending[i].due_ms = ms_now() + 2;
        g_pending[i].channel = ds->channel;
        g_pending[i].length = length;
        memcpy(g_pending[i].mpdu, mpdu, length);
        return;
    }
}

static void air_deliver_due(void)
{
    for (unsigned i = 0; i < sizeof(g_pending) / sizeof(g_pending[0]); ++i) {
        struct pending *p = &g_pending[i];
        if (!p->used || (int32_t)(ms_now() - p->due_ms) < 0) continue;
        p->used = false;
        if (!g_radio_on || g_channel != p->channel) continue;
        uint8_t item[4 + 3 + 300];
        const uint32_t stamp = (uint32_t)g_us;
        memcpy(item, &stamp, 4);
        item[4] = p->channel;
        item[5] = (uint8_t)-40;
        item[6] = 0;
        memcpy(item + 7, p->mpdu, p->length);
        ring_push(item, 7 + p->length);
    }
}

static void ds_beacon(struct ds *ds)
{
    uint8_t mpdu[24 + 12 + 2 + 0x34];
    memset(mpdu, 0, sizeof(mpdu));
    mpdu[0] = 0x80;
    memset(mpdu + 4, 0xFF, 6);
    memcpy(mpdu + 10, ds->mac, 6);
    memcpy(mpdu + 16, ds->mac, 6);
    uint8_t *body = mpdu + 24;
    body[8] = 100; /* beacon interval */
    uint8_t *tag = body + 12;
    tag[0] = 221;
    tag[1] = 0x34;
    uint8_t *info = tag + 2;
    info[0] = 0x00, info[1] = 0x1F, info[2] = 0x32, info[3] = 21;
    info[4] = ds->comm_id >> 24, info[5] = ds->comm_id >> 16, info[6] = ds->comm_id >> 8, info[7] = ds->comm_id;
    info[8] = ds->id;
    info[12] = ds->network_id >> 24, info[13] = ds->network_id >> 16, info[14] = ds->network_id >> 8, info[15] = ds->network_id;
    info[16] = ds->total_nodes;
    info[17] = ds->max_nodes;
    info[0x33] = 0;
    air_queue(ds, mpdu, sizeof(mpdu));
}

static void ds_mgmt(struct ds *ds, uint16_t frame_control, const uint8_t *body, size_t length)
{
    uint8_t mpdu[64];
    size_t size = udsBuildMgmtFrame(mpdu, sizeof(mpdu), frame_control, ds->mac, g_board_mac, ds->mac, ds->seq++, body, length);
    air_queue(ds, mpdu, size);
}

static void ds_data(struct ds *ds, const uint8_t *plain, size_t length)
{
    uint8_t mpdu[300];
    size_t size = udsBuildDataFrame(mpdu, sizeof(mpdu), ds->key, plain, length, ds->mac, g_board_mac, ds->mac, UDS_DS_FROM, ++ds->pn,
                                    ds->seq++);
    air_queue(ds, mpdu, size);
}

static void ds_send_away(struct ds *ds)
{
    static const uint8_t reason[2] = {0x01, 0x00};
    ds_mgmt(ds, UDS_FC_DEAUTH, reason, sizeof(reason));
}

/* A frame the board sent: the 3DS it is addressed to, on the board's channel, takes it */
static void ds_receive(const uint8_t *mpdu, size_t length)
{
    if (length < 24) return;
    const uint16_t frame_control = (uint16_t)(mpdu[0] | (mpdu[1] << 8));
    const unsigned type = (frame_control >> 2) & 3, subtype = (frame_control >> 4) & 0xF;
    const uint8_t *a1 = mpdu + 4;
    memcpy(g_board_mac, mpdu + 10, 6);
    for (unsigned i = 0; i < g_ds_count; ++i) {
        struct ds *ds = &g_ds[i];
        if (memcmp(a1, ds->mac, 6) || g_channel != ds->channel) continue;
        if (type == 0 && subtype == 0xB) { /* authentication: open system, accepted */
            ++ds->auths;
            const uint8_t body[6] = {0, 0, 2, 0, 0, 0};
            ds_mgmt(ds, UDS_FC_AUTH, body, sizeof(body));
        } else if (type == 0 && subtype == 0x0) { /* association request */
            const uint8_t body[6] = {0x31, 0x04, ds->mode == DS_REFUSE_ASSOC ? 1 : 0, 0, 0x01, 0xC0};
            ds_mgmt(ds, UDS_FC_ASSOC_RESPONSE, body, sizeof(body));
        } else if (type == 0 && subtype == 0xC) {
            ++ds->deauths_heard;
        } else if (type == 2 && (frame_control & 0x4000)) {
            ++ds->data_heard;
            uint8_t plain[300];
            size_t plain_length = 0;
            struct UDSDataFrameInfo info;
            if (!udsOpenDataFrame(ds->key, mpdu, length, plain, &plain_length, &info)) continue;
            if (plain_length >= 10 && plain[6] == 0x88 && plain[7] == 0x8E && plain[8] == 0x02 && plain[9] == 0x01) {
                /* EAPoL-Start: the board is let in as node 2 */
                uint8_t logoff[8 + 48];
                memset(logoff, 0, sizeof(logoff));
                const uint8_t llc[8] = {0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8E};
                memcpy(logoff, llc, 8);
                logoff[8] = 0x02, logoff[9] = 0x02;
                logoff[12] = 0x00, logoff[13] = 0x02;
                logoff[8 + 18] = 2;
                ds_data(ds, logoff, sizeof(logoff));
                ++ds->admitted;
                if (ds->mode == DS_SEND_AWAY) ds->send_away_ms = ms_now() + 300;
            }
        }
    }
}

static struct ds *ds_add(const char *name, uint8_t last, uint8_t channel, uint32_t comm_id, enum ds_mode mode)
{
    struct ds *ds = &g_ds[g_ds_count++];
    memset(ds, 0, sizeof(*ds));
    ds->name = name;
    const uint8_t mac[6] = {0x40, 0xF4, 0x07, 0x10, 0x20, last}; /* a maker's address, not a board's */
    memcpy(ds->mac, mac, 6);
    ds->channel = channel;
    ds->comm_id = comm_id;
    ds->network_id = 0x51000000u | last;
    ds->id = 1;
    ds->total_nodes = 1;
    ds->max_nodes = 2;
    ds->mode = mode;
    ds->beaconing = true;
    ds->next_beacon_ms = ms_now() + 10 * last % 100;
    static const uint8_t passphrase[12] = {'T', 'R', 'L', '_', 'N', 'E', 'T', 'W', 'O', 'R', 'K', 0};
    udsCcmpDeriveKey(kSlotKey, passphrase, sizeof(passphrase), comm_id, ds->network_id, ds->mac, ds->id, ds->key);
    return ds;
}

/* Running ------------------------------------------------------------------------------------------------------------------------ */

static void tick(void)
{
    g_us += 1000;
    for (unsigned i = 0; i < g_ds_count; ++i) {
        struct ds *ds = &g_ds[i];
        if (ds->beaconing && (int32_t)(ms_now() - ds->next_beacon_ms) >= 0) {
            ds->next_beacon_ms += 100;
            ds_beacon(ds);
        }
        if (ds->send_away_ms && (int32_t)(ms_now() - ds->send_away_ms) >= 0) {
            ds->send_away_ms = 0;
            ds_send_away(ds);
        }
    }
    air_deliver_due();
    if (s_active) service();
}

static void run_ms(unsigned ms)
{
    for (unsigned i = 0; i < ms; ++i) tick();
}

/* Runs until `done` or `limit` ms; true if done */
static bool run_until(bool (*done)(void), unsigned limit)
{
    for (unsigned i = 0; i < limit; ++i) {
        if (done()) return true;
        tick();
    }
    return done();
}

static void request(uint8_t type, const uint8_t *data, uint8_t length)
{
    struct request r = {.type = type, .seq = 1, .length = length};
    if (length) memcpy(r.data, data, length);
    handle(&r);
}

/* A page's start: self-paced, the generation the room's */
static void page_start(void)
{
    uint8_t data[1 + 16 + 20] = {UDS_GB_START_SELF_PACED | UDS_GB_START_DETECT | UDS_GB_START_LOG};
    const char *name = "Tester";
    for (int i = 0; name[i]; ++i) data[17 + 2 * i] = (uint8_t)name[i];
    request(UDS_CMD_GB_START, data, sizeof(data));
}

static void reset(void)
{
    if (s_active) stop_wrapper();
    while (g_ring_head) {
        size_t length;
        void *item = xRingbufferReceive(NULL, &length, 0);
        vRingbufferReturnItem(NULL, item);
    }
    memset(g_pending, 0, sizeof(g_pending));
    g_ds_count = 0;
    g_radio_stops = 0;
    g_radio_stop_ms = 0;
    g_replies = 0;
    g_us += 60 * 1000000LL;
}

static struct ds *g_watch;
static bool in_watched_room(void) { return s_room.state == UDS_ROOM_JOINED && !memcmp(s_room.host.mac, g_watch->mac, 6); }
static bool radio_off(void) { return !g_radio_on; }

static int g_failures;
static void check(bool ok, const char *what)
{
    printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

#define GOLD_INTL 0x00172610u   /* English Gold */
#define GOLD_JP 0x00172310u     /* Japanese Gold */
#define RED_INTL 0x00171010u    /* English Red */

/* The tests ---------------------------------------------------------------------------------------------------------------------- */

static void test_said_no(void)
{
    printf("A 3DS lets the board in and sends it away (its player said no); another 3DS hosts on another channel\n");
    reset();
    struct ds *a = ds_add("A", 1, 1, GOLD_INTL, DS_SEND_AWAY);
    struct ds *b = ds_add("B", 2, 11, GOLD_JP, DS_ACCEPT);
    page_start();
    g_watch = a;
    check(run_until(in_watched_room, 3000), "the board joins A's room first (channel 1 comes first)");
    g_watch = b;
    const bool joined_b = run_until(in_watched_room, 15000);
    check(joined_b, "the board joins B's room within 15 s");
    check(a->admitted == 1, "A is not asked again while it is turned away");
    run_ms(25000);
    check(s_room.state == UDS_ROOM_JOINED && !memcmp(s_room.host.mac, b->mac, 6), "the board stays in B's room");
}

static void test_refused(void)
{
    printf("A 3DS refuses the association; another 3DS hosts on another channel\n");
    reset();
    struct ds *a = ds_add("A", 1, 1, GOLD_INTL, DS_REFUSE_ASSOC);
    struct ds *b = ds_add("B", 2, 11, GOLD_INTL, DS_ACCEPT);
    page_start();
    g_watch = b;
    check(run_until(in_watched_room, 15000), "the board joins B's room within 15 s");
    check(a->auths == 1, "A is tried once");
}

static void test_full_room(void)
{
    printf("A 3DS's room is full; another's is open\n");
    reset();
    struct ds *a = ds_add("A", 1, 1, GOLD_INTL, DS_ACCEPT);
    a->total_nodes = 2;
    struct ds *b = ds_add("B", 2, 11, GOLD_INTL, DS_ACCEPT);
    page_start();
    g_watch = b;
    check(run_until(in_watched_room, 5000), "the board joins B's room");
    check(a->auths == 0, "the full room is not tried");
}

static void test_after_session(void)
{
    printf("A 3DS's session ends after its game played; it closes its room and another 3DS hosts on another channel\n");
    reset();
    struct ds *a = ds_add("A", 1, 1, GOLD_INTL, DS_ACCEPT);
    struct ds *b = ds_add("B", 2, 11, GOLD_INTL, DS_ACCEPT);
    b->beaconing = false;
    page_start();
    g_watch = a;
    check(run_until(in_watched_room, 3000), "the board joins A's room");
    s_session->unitsReceived = 400; /* its game played */
    a->beaconing = false;
    ds_send_away(a);
    b->beaconing = true;
    b->next_beacon_ms = ms_now();
    const uint32_t from = ms_now();
    g_watch = b;
    check(run_until(in_watched_room, 15000), "the board joins B's room");
    check(ms_now() - from < 3000, "within 3 s (the radio leaves A's channel at once)");
    run_ms(100);
    check(!s_refused.on || memcmp(s_refused.mac, a->mac, 6), "A is not taken for a 3DS that turned the board away");
}

static void test_stop_gen2_leave(void)
{
    printf("The page stops while the board is in a Gen 2 room, and the 3DS's game then announces it is leaving\n");
    reset();
    struct ds *a = ds_add("A", 1, 1, GOLD_INTL, DS_ACCEPT);
    page_start();
    g_watch = a;
    check(run_until(in_watched_room, 3000), "the board joins A's room");
    run_ms(500);
    request(UDS_CMD_GB_STOP, NULL, 0);
    check(g_radio_on, "the stop leaves the radio on");
    const uint8_t xfer[1] = {0x00};
    request(UDS_CMD_GB_XFER, xfer, 1);
    check(g_replies == 1 && g_last_reply[0] == UDS_WIRE_IDLE_LINE, "the page's link is as stopped (an idle line to a transfer)");
    run_ms(1500);
    const unsigned data_before = a->data_heard;
    s_session->hostLeaving = true; /* the 3DS's end-of-session record */
    const uint32_t leaving_ms = ms_now();
    check(run_until(radio_off, 3000), "the board stops after the leave");
    check(a->data_heard - data_before >= 2, "it answered with its own record, twice");
    check(a->deauths_heard == 1, "it left the network");
    check(g_radio_stop_ms - leaving_ms >= LEAVE_DELAY_MS && g_radio_stop_ms - leaving_ms < LEAVE_DELAY_MS + 300,
          "it stopped some 400 ms after the 3DS's record");
    check(!s_active, "the wrapper is stopped");
}

static void test_stop_gen1_silent(void)
{
    printf("The page stops while the board is in a Gen 1 room, and the 3DS says nothing\n");
    reset();
    struct ds *a = ds_add("A", 1, 1, RED_INTL, DS_ACCEPT);
    page_start();
    g_watch = a;
    check(run_until(in_watched_room, 3000), "the board joins A's room");
    const uint32_t stop_ms = ms_now();
    request(UDS_CMD_GB_STOP, NULL, 0);
    check(run_until(radio_off, 10000), "the board stops");
    check(a->deauths_heard == 1, "it left the network first");
    check(g_radio_stop_ms - stop_ms >= PART_WAIT_MS && g_radio_stop_ms - stop_ms < PART_WAIT_MS + 300, "after PART_WAIT_MS");
    check(a->admitted == 1, "it joined nothing meanwhile");
}

static void test_stop_then_start(void)
{
    printf("The page stops while the board is in a room and starts again at once\n");
    reset();
    struct ds *a = ds_add("A", 1, 1, GOLD_INTL, DS_ACCEPT);
    page_start();
    g_watch = a;
    check(run_until(in_watched_room, 3000), "the board joins A's room");
    request(UDS_CMD_GB_STOP, NULL, 0);
    run_ms(50);
    page_start();
    check(s_active && !s_part.on && g_radio_stops == 1 && g_radio_on, "the new start stops the old link and starts afresh");
    check(s_room.state == UDS_ROOM_SCAN, "and scans");
}

static void test_stop_scanning(void)
{
    printf("The page stops while the board is still looking for a room\n");
    reset();
    page_start();
    run_ms(1000);
    request(UDS_CMD_GB_STOP, NULL, 0);
    check(!g_radio_on && !s_active, "the board stops at once");
}

/* A beacon of `ds`'s room as the radio gives it to the Switch mode's watch (from the 802.11 header on) */
static size_t beacon_frame(const struct ds *ds, uint8_t *out)
{
    memset(g_pending, 0, sizeof(g_pending));
    ds_beacon((struct ds *)ds);
    memcpy(out, g_pending[0].mpdu, g_pending[0].length);
    const size_t length = g_pending[0].length;
    memset(g_pending, 0, sizeof(g_pending));
    return length;
}

#define GREEN_JP 0x00170D10u    /* Japanese Green */
#define GOLD_KR 0x00173510u     /* Korean Gold */
#define RED_JP 0x00170C90u      /* Japanese Red, as a retail 3DS hosts it */

static void test_standalone_languages(void)
{
    printf("On its own (a cartridge on its link port, or the Switch mode watching for a room): Japanese and Korean rooms count too\n");
    reset();
    struct ds *green = ds_add("green", 1, 1, GREEN_JP, DS_ACCEPT);
    struct ds *gold_jp = ds_add("gold-jp", 2, 6, GOLD_JP, DS_ACCEPT);
    struct ds *gold_kr = ds_add("gold-kr", 3, 11, GOLD_KR, DS_ACCEPT);
    struct ds *red = ds_add("red", 4, 1, RED_INTL, DS_ACCEPT);
    uint8_t frame[128];
    uint32_t network = 0;
    check(gbwrap_ds_room(frame, beacon_frame(green, frame), &network) == 1 && network == green->network_id,
          "the Switch mode's watch takes a Japanese Green room as Gen 1");
    check(gbwrap_ds_room(frame, beacon_frame(gold_jp, frame), NULL) == 2, "and a Japanese Gold room as Gen 2");
    check(gbwrap_ds_room(frame, beacon_frame(gold_kr, frame), NULL) == 2, "and a Korean Gold room as Gen 2");
    check(gbwrap_ds_room(frame, beacon_frame(red, frame), NULL) == 1, "and an English Red room as before");
    struct ds red_jp = *red;
    red_jp.comm_id = RED_JP;
    check(gbwrap_ds_room(frame, beacon_frame(&red_jp, frame), NULL) == 1, "and a Japanese Red room, whose comm id ends in 90");
    struct ds other = *red;
    other.comm_id = 0x00180010u;
    check(gbwrap_ds_room(frame, beacon_frame(&other, frame), NULL) == 0, "but not another game's");
    other = *gold_jp;
    other.total_nodes = 2;
    check(gbwrap_ds_room(frame, beacon_frame(&other, frame), NULL) == 0, "nor a full room");
    other = *gold_jp;
    other.mac[0] = 0x02, other.mac[1] = 0x47, other.mac[2] = 0x42;
    check(gbwrap_ds_room(frame, beacon_frame(&other, frame), NULL) == 0, "nor another board's");

    memset(&s_air, 0, sizeof(s_air));
    const struct UDSRoomHost heard = {.commId = GOLD_KR};
    air_remember_host(gold_kr->mac, gold_kr->channel, &heard);
    check(ds_room_heard(), "a Korean 3DS's room on the air makes a waiting cartridge player 1");

    struct UDSRoomHost host;
    memset(&host, 0, sizeof(host));
    host.maxNodes = 2;
    host.totalNodes = 1;
    memcpy(host.mac, green->mac, 6);
    memset(&s_cf, 0, sizeof(s_cf));
    s_cf.on = true;
    s_cf.gen = 1;
    s_cf.gen_ms = s_now;
    s_cf.player = 1;
    host.commId = GREEN_JP;
    check(cart_first_accept(NULL, &host), "a Gen 1 cartridge joins a Japanese Green room");
    memset(&s_cf, 0, sizeof(s_cf));
    s_cf.on = true;
    s_cf.gen = 2;
    s_cf.gen_ms = s_now;
    s_cf.player = 1;
    s_cf.menu = 0x71;
    host.commId = GOLD_KR;
    check(cart_first_accept(NULL, &host), "a Gen 2 cartridge joins a Korean Gold room");
    host.commId = GOLD_JP;
    check(cart_first_accept(NULL, &host), "and a Japanese Gold room");
    check(room_family(GOLD_JP) == UDS_WIRE_FAMILY_JP && room_family(GREEN_JP) == UDS_WIRE_FAMILY_JP &&
              room_family(GOLD_KR) == UDS_WIRE_FAMILY_KR && room_family(RED_INTL) == UDS_WIRE_FAMILY_INTL,
          "and the wire takes each room's language (room_joined)");
    memset(&s_cf, 0, sizeof(s_cf));
    memset(&s_air, 0, sizeof(s_air));
}

static void test_page_japanese_red(void)
{
    printf("The page trades with a Japanese Red (its room's comm id ends in 90, not 10)\n");
    reset();
    struct ds *a = ds_add("red-jp", 1, 1, RED_JP, DS_ACCEPT);
    page_start();
    g_watch = a;
    check(run_until(in_watched_room, 3000), "the board joins its room");
    check(udsWireGeneration(&s_wire) == 1, "as a Gen 1 game's");
    check(s_wire.family == UDS_WIRE_FAMILY_JP, "and the wire takes the Japanese blocks");
}

int main(int argc, char **argv)
{
    g_verbose = argc > 1 && !strcmp(argv[1], "-v");
    s_send = host_send;
    s_session = calloc(1, sizeof(*s_session));
    s_buffers = calloc(1, sizeof(*s_buffers));
    test_said_no();
    test_refused();
    test_full_room();
    test_after_session();
    test_stop_gen2_leave();
    test_stop_gen1_silent();
    test_stop_then_start();
    test_stop_scanning();
    test_standalone_languages();
    test_page_japanese_red();
    printf(g_failures ? "%d FAILED\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
