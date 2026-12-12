/* Host test of the link port behind a GB-Link (components/vc_adapter/gblink_port.c) against a model of the GB-Link's Game Boy mode
   and a Pokemon cartridge at a Cable Club receptionist. Build and run from the firmware directory:

       cc -std=gnu17 -Wall -Wextra -DCONFIG_UDS_LINK_PORT=1 -I tools/host_stubs -I components/vc_adapter tools/gblink_port_test.c \
          -o build/host-tests/gblink_port_test && build/host-tests/gblink_port_test

   The GB-Link model follows GBLink-Firmware src/sections/gbProtocol.hpp and src/module/gb.cpp: Game Boy mode starts active with
   idle byte 00 and reports 0xFF0A; passive answers each transfer with the byte loaded at the end of the one before (the next queued
   byte, else the idle byte; the idle byte first after the passive program starts) and reports the Game Boy's byte for transfers that
   used a queued one; active clocks each byte of a data frame and returns the replies as one frame. The cartridge offers 01 as the
   master once a frame; an offer answered 01 makes it the slave, 02 the master (pret home/serial.asm, Serial). As the slave it answers
   its handshake byte and then its sync (61, Gen 2) to each clock. As the master it clocks a byte once a frame, and then a run of
   bytes, one every 1.2 ms as in a block. The test plays the wrapper's player 2 loop (gbwrap.c port_poll, cart_first_clock), and for player 1 the player-1 task's use
   of the slave mode (player1.c). */

#include "../components/vc_adapter/gblink_port.c"

#include <stdio.h>
#include <stdlib.h>

/* ---- the clock */

static int64_t g_us;
int64_t esp_timer_get_time(void) { return g_us; }

/* ---- GB-Link -> board bytes, each with the time it arrives */

#define WIRE 8192
static struct { uint8_t byte; int64_t at; } g_wire[WIRE];
static size_t g_wire_head, g_wire_tail;
#define UART_US_PER_BYTE 11 /* 921600 baud */

static void gblink_emit(uint8_t channel, const uint8_t *payload, size_t length, int64_t at)
{
    const uint8_t header[5] = {SYNC0, SYNC1, channel, (uint8_t)length, (uint8_t)(length >> 8)};
    for (size_t i = 0; i < 5 + length; ++i) {
        g_wire[g_wire_head % WIRE].byte = i < 5 ? header[i] : payload[i - 5];
        g_wire[g_wire_head % WIRE].at = at + (int64_t)i * UART_US_PER_BYTE;
        ++g_wire_head;
    }
}

static void gblink_status(uint16_t code, int64_t at)
{
    const uint8_t payload[2] = {(uint8_t)code, (uint8_t)(code >> 8)};
    gblink_emit(CHANNEL_STATUS, payload, sizeof(payload), at);
}

/* ---- the cartridge */

enum cart_state { CART_OFFERING, CART_SLAVE, CART_MASTER };
static struct {
    enum cart_state state;
    int64_t next_offer_us;
    unsigned clocked; /* bytes clocked by the GB-Link since it became the slave */
    unsigned slaves, masters;
} g_cart;
#define FRAME_US 16743
#define CART_SYNC 0x61

static void cart_receptionist(void)
{
    g_cart.state = CART_OFFERING;
    g_cart.next_offer_us = g_us + 3000;
}

/* As the slave, a byte clocked by the GB-Link: its reply. */
static uint8_t cart_clocked(uint8_t in)
{
    (void)in;
    if (g_cart.state != CART_SLAVE) return 0xFF; /* its own clock: it does not listen to one from outside */
    return g_cart.clocked++ == 0 ? 0x02 : CART_SYNC;
}

/* As the master: the bytes it clocks (k-th: MASTER_BYTE(k)) and the replies it got. */
#define MASTER_US 1200
#define MASTER_BYTE(k) ((uint8_t)(0x20 + (k)))
static struct {
    unsigned sent;
    uint8_t got[1024];
    int64_t next_us, every_us;
} g_master;

/* Its offer went out and `in` came back. */
static void cart_offer_answered(uint8_t in)
{
    if (in == 0x01) {
        g_cart.state = CART_SLAVE;
        g_cart.clocked = 0;
        ++g_cart.slaves;
    } else if (in == 0x02) {
        g_cart.state = CART_MASTER;
        ++g_cart.masters;
        g_master.sent = 0;
        g_master.every_us = FRAME_US;
        g_master.next_us = g_us + FRAME_US;
    }
}

/* ---- GB-Link */

static struct {
    bool powered, gb_mode, passive, volts5;
    uint8_t idle, loaded;
    bool scheduled;
    uint8_t queue[64];
    size_t queue_head, queue_tail;
    uint8_t parse[5 + MAX_PAYLOAD];
    size_t parse_length;
    unsigned mode_entries, mode_entries_at_3v3;
    unsigned actives, restarts; /* CMD_ACTIVE heard; CMD_RESTART heard while passive */
    int64_t busy_until; /* active: the last clocked byte's reply goes out then */
} g_gblink;

static void gblink_clear_passive(void)
{
    g_gblink.scheduled = false;
    g_gblink.queue_head = g_gblink.queue_tail = 0;
}

static void gblink_start_passive(void)
{
    gblink_clear_passive();
    g_gblink.loaded = g_gblink.idle;
}

static void gblink_command(const uint8_t *bytes, size_t count)
{
    switch (bytes[0]) {
    case CMD_SET_MODE:
        if (count < 2 || bytes[1] != MODE_GB_LINK) break;
        ++g_gblink.mode_entries;
        if (!g_gblink.volts5) ++g_gblink.mode_entries_at_3v3;
        g_gblink.gb_mode = true;
        g_gblink.passive = false;
        g_gblink.idle = 0;
        gblink_clear_passive();
        gblink_status(STATUS_GB_MODE_ACTIVE, g_us + 200);
        break;
    case CMD_ACTIVE:
        ++g_gblink.actives;
        g_gblink.passive = false;
        break;
    case CMD_PASSIVE:
        if (g_gblink.passive) break;
        g_gblink.passive = true;
        gblink_start_passive();
        break;
    case CMD_IDLE_BYTE:
        if (count >= 2) g_gblink.idle = bytes[1];
        break;
    case CMD_RESTART:
        if (g_gblink.passive) {
            ++g_gblink.restarts;
            gblink_start_passive();
        }
        break;
    case CMD_VOLTAGE_3V3: g_gblink.volts5 = false; break;
    case CMD_VOLTAGE_5V: g_gblink.volts5 = true; break;
    default: break;
    }
}

static void gblink_data(const uint8_t *bytes, size_t count)
{
    if (!g_gblink.gb_mode) return;
    if (g_gblink.passive) {
        for (size_t i = 0; i < count; ++i) g_gblink.queue[g_gblink.queue_head++ % sizeof(g_gblink.queue)] = bytes[i];
        return;
    }
    uint8_t replies[MAX_PAYLOAD];
    for (size_t i = 0; i < count; ++i) replies[i] = cart_clocked(bytes[i]);
    /* 8 bits at 8 kHz each */
    const int64_t start = g_gblink.busy_until > g_us ? g_gblink.busy_until : g_us;
    g_gblink.busy_until = start + (int64_t)count * 1000;
    gblink_emit(CHANNEL_DATA, replies, count, g_gblink.busy_until);
}

static void gblink_hears(const uint8_t *bytes, size_t length)
{
    if (!g_gblink.powered) return;
    for (size_t i = 0; i < length; ++i) {
        if (g_gblink.parse_length < sizeof(g_gblink.parse)) g_gblink.parse[g_gblink.parse_length++] = bytes[i];
        if (g_gblink.parse_length == 1 && g_gblink.parse[0] != SYNC0) g_gblink.parse_length = 0;
        if (g_gblink.parse_length == 2 && g_gblink.parse[1] != SYNC1) g_gblink.parse_length = 0;
        if (g_gblink.parse_length < 5) continue;
        const size_t payload = g_gblink.parse[3] | (g_gblink.parse[4] << 8);
        if (g_gblink.parse_length < 5 + payload) continue;
        if (g_gblink.parse[2] == CHANNEL_COMMAND && payload) gblink_command(g_gblink.parse + 5, payload);
        if (g_gblink.parse[2] == CHANNEL_DATA) gblink_data(g_gblink.parse + 5, payload);
        g_gblink.parse_length = 0;
    }
}

/* A byte the cartridge clocked: passive answers it with the byte it loaded, anything else leaves the line high. */
static uint8_t gblink_clocked(uint8_t received)
{
    if (!g_gblink.powered || !g_gblink.gb_mode || !g_gblink.passive) return 0xFF;
    const uint8_t answer = g_gblink.loaded;
    if (g_gblink.scheduled) gblink_emit(CHANNEL_DATA, &received, 1, g_us + 100);
    g_gblink.scheduled = false;
    g_gblink.loaded = g_gblink.idle;
    if (g_gblink.queue_tail != g_gblink.queue_head) {
        g_gblink.loaded = g_gblink.queue[g_gblink.queue_tail++ % sizeof(g_gblink.queue)];
        g_gblink.scheduled = true;
    }
    return answer;
}

/* The cartridge clocks an offer. */
static void cart_offers(void)
{
    cart_offer_answered(gblink_clocked(0x01));
}

/* The master clocks its next byte. */
static void cart_master_clocks(void)
{
    const uint8_t reply = gblink_clocked(MASTER_BYTE(g_master.sent));
    if (g_master.sent < sizeof(g_master.got)) g_master.got[g_master.sent] = reply;
    ++g_master.sent;
    g_master.next_us += g_master.every_us;
}

/* ---- time passes */

static void world_until(int64_t until)
{
    while (g_us < until) {
        int64_t next = until;
        if (g_cart.state == CART_OFFERING && g_cart.next_offer_us < next) next = g_cart.next_offer_us;
        if (g_cart.state == CART_MASTER && g_master.next_us < next) next = g_master.next_us;
        g_us = next;
        if (g_cart.state == CART_OFFERING && g_us >= g_cart.next_offer_us) {
            cart_offers();
            g_cart.next_offer_us += FRAME_US;
        }
        if (g_cart.state == CART_MASTER && g_us >= g_master.next_us) cart_master_clocks();
    }
}

/* ---- ESP-IDF UART stubs */

int uart_driver_install(int uart, int rx, int tx, int size, void *queue, int flags)
{
    (void)uart; (void)rx; (void)tx; (void)size; (void)queue; (void)flags;
    return ESP_OK;
}
int uart_param_config(int uart, const uart_config_t *config) { (void)uart; (void)config; return ESP_OK; }
int uart_set_pin(int uart, int tx, int rx, int rts, int cts) { (void)uart; (void)tx; (void)rx; (void)rts; (void)cts; return ESP_OK; }
int uart_intr_config(int uart, const uart_intr_config_t *config) { (void)uart; (void)config; return ESP_OK; }
int uart_wait_tx_done(int uart, TickType_t wait) { (void)uart; (void)wait; return ESP_OK; }

int uart_write_bytes(int uart, const void *bytes, size_t length)
{
    (void)uart;
    world_until(g_us + (int64_t)length * UART_US_PER_BYTE);
    gblink_hears(bytes, length);
    return (int)length;
}

static size_t arrived(void)
{
    size_t count = 0;
    while (g_wire_tail + count != g_wire_head && g_wire[(g_wire_tail + count) % WIRE].at <= g_us) ++count;
    return count;
}

int uart_get_buffered_data_len(int uart, size_t *size)
{
    (void)uart;
    *size = arrived();
    return ESP_OK;
}

int uart_read_bytes(int uart, void *buffer, uint32_t length, TickType_t wait)
{
    (void)uart;
    if (!arrived()) {
        const int64_t until = g_us + (int64_t)wait * 1000;
        const int64_t first = g_wire_tail != g_wire_head ? g_wire[g_wire_tail % WIRE].at : INT64_MAX;
        world_until(first < until ? first : until);
    }
    uint32_t count = 0;
    while (count < length && arrived()) ((uint8_t *)buffer)[count++] = g_wire[g_wire_tail++ % WIRE].byte;
    return (int)count;
}

/* ---- the wrapper's player 2 loop (gbwrap.c port_poll, cart_first_clock), until `until` */

static struct {
    bool offered;  /* linkport_answer_taken gave the cartridge's 01 */
    int gen;
    uint8_t sync;
    unsigned syncs;
    int64_t next_us;
} g_wrap;

static void wrapper_run(int64_t until)
{
    while (g_us < until) {
        gblink_port_answer(!g_wrap.gen ? 0x01 : -1);
        uint8_t offer;
        if (gblink_port_answer_taken(&offer) && offer == 0x01) g_wrap.offered = true;
        if (g_us >= g_wrap.next_us) {
            const uint8_t reply = gblink_port_exchange(!g_wrap.gen ? 0x01 : CART_SYNC);
            g_wrap.next_us = g_us + 2000;
            if (!g_wrap.gen && (reply == 0x60 || reply == 0x61)) {
                if (reply == g_wrap.sync && ++g_wrap.syncs >= 2) g_wrap.gen = reply == 0x61 ? 2 : 1;
                if (reply != g_wrap.sync) g_wrap.syncs = 1;
                g_wrap.sync = reply;
            }
        }
        world_until(g_us + 1000); /* the wrapper's task waits a tick between passes */
    }
}

/* ---- the player-1 task behind a GB-Link (player1.c pass_ahead): the exchanges reported, and its replies (A0, A1, ...) kept two ahead */

#define P1_REPLY(k) ((uint8_t)(0xA0 + (k)))
static struct {
    unsigned queued, taken, leftovers;
    bool leftovers_first, in_order, replies_in_order;
    unsigned first_k; /* the cartridge's byte of the session's first exchange */
} g_p1;

static void player1_run(int64_t until)
{
    while (g_us < until) {
        uint8_t in, sent;
        bool reply;
        while (gblink_port_slave_take(&in, &sent, &reply)) {
            if (!g_p1.taken) g_p1.first_k = (uint8_t)(in - MASTER_BYTE(0));
            if (in != MASTER_BYTE(g_p1.first_k + g_p1.taken)) g_p1.in_order = false;
            if (!reply) {
                if (g_p1.taken != g_p1.leftovers) g_p1.leftovers_first = false;
                ++g_p1.leftovers;
            } else if (sent != P1_REPLY(g_p1.taken - g_p1.leftovers)) {
                g_p1.replies_in_order = false;
            }
            ++g_p1.taken;
        }
        while (gblink_port_slave_ahead() < 2) gblink_port_slave_queue(P1_REPLY(g_p1.queued++));
        gblink_port_slave_wait(1);
    }
}

/* ---- */

static int g_failures;

static void check(bool ok, const char *what)
{
    if (ok) return;
    ++g_failures;
    fprintf(stderr, "FAIL at %.1f ms: %s\n", g_us / 1000.0, what);
}

int main(void)
{
    /* The board starts first; the GB-Link powers up 1.2 s later, its port at 3.3 V. The cartridge is at a receptionist already. */
    gblink_port_use(20, 19);
    cart_receptionist();
    check(gblink_port_init() == ESP_OK, "the port opens");
    wrapper_run(1200000);
    check(!g_cart.slaves && !g_cart.masters, "nothing answers the cartridge before the GB-Link is up");
    g_gblink.powered = true;
    wrapper_run(1800000);
    check(g_gblink.mode_entries >= 1, "a GB-Link that powers up after the board is put in Game Boy mode");
    check(g_gblink.mode_entries_at_3v3 == 0, "its port is at 5 V before Game Boy mode starts");
    check(g_cart.slaves == 1, "the cartridge's offer is answered 01: it is the slave");
    check(!g_cart.masters, "it is never made the master (player 1)");
    check(g_wrap.offered, "the wrapper hears that its offer was taken");
    check(g_wrap.gen == 2, "the cartridge's sync comes back from the GB-Link's clock: Gen 2");
    check(!g_gblink.passive, "the GB-Link clocks it (active)");
    const unsigned entries = g_gblink.mode_entries;

    /* The session runs and ends; the wrapper gives the port up. The cartridge is reset and offers again; the wrapper starts over. */
    wrapper_run(g_us + 500000);
    check(!g_gblink.passive, "the slave stays clocked while the wrapper runs");
    gblink_port_release();
    memset(&g_wrap, 0, sizeof(g_wrap));
    cart_receptionist();
    wrapper_run(g_us + 1000000);
    check(g_cart.slaves == 2 && !g_cart.masters, "after a release, a cartridge at a receptionist again is the slave again");
    check(g_wrap.gen == 2, "and its sync is heard again");
    check(g_gblink.mode_entries == entries, "Game Boy mode is asked for once while the GB-Link is in it");

    /* Player 1: the wrapper answers the offer 02 and hears the cartridge's bytes, once a frame; the player-1 task takes over the
       answers as they are and keeps its replies queued at the GB-Link, and the cartridge then clocks a run of bytes. */
    gblink_port_release();
    memset(&g_wrap, 0, sizeof(g_wrap));
    cart_receptionist();
    const unsigned actives = g_gblink.actives;
    const int64_t offers_until = g_us + 500000;
    while (g_cart.state != CART_MASTER && g_us < offers_until) {
        gblink_port_answer(0x02);
        uint8_t taken;
        while (gblink_port_answer_taken(&taken)) {
        }
        world_until(g_us + 1000);
    }
    check(g_cart.masters == 1, "the cartridge's offer answered 02: it is the master (player 1)");
    int heard = -1;
    for (const int64_t until = g_us + 3 * FRAME_US; g_us < until;) {
        uint8_t taken;
        while (gblink_port_answer_taken(&taken)) heard = taken;
        world_until(g_us + 1000);
    }
    check(heard == MASTER_BYTE(g_master.sent - 1), "the wrapper hears each of the master's bytes before the session");
    const unsigned sent_before = g_master.sent;
    gblink_port_slave_start();
    const unsigned left = gblink_port_slave_ahead();
    g_p1.leftovers_first = g_p1.in_order = g_p1.replies_in_order = true;
    player1_run(g_us + 3 * FRAME_US);
    g_master.every_us = MASTER_US;
    player1_run(g_us + 300 * MASTER_US);
    gblink_port_slave_stop();
    const unsigned run = g_master.sent - sent_before;
    check(g_gblink.passive && g_gblink.actives == actives && !g_gblink.restarts,
          "the GB-Link stays passive throughout, its passive program never restarted");
    check(g_p1.taken + 2 >= run, "every byte of the run is reported (none answered unseen)");
    check(g_p1.in_order, "the exchanges come in the cartridge's order, none missing");
    check(heard >= 0 && g_p1.first_k == (unsigned)(heard - MASTER_BYTE(0)) + 1, "the session's first is the byte after the last one heard");
    check(g_p1.leftovers == left && g_p1.leftovers_first, "the answers queued before the session come first, marked as such");
    check(g_p1.replies_in_order, "each exchange after them went out with the task's next reply");
    bool got_replies = g_p1.taken > g_p1.leftovers + 200;
    for (unsigned i = g_p1.leftovers; i < g_p1.taken && got_replies; ++i) {
        const unsigned k = g_p1.first_k + i;
        if (k < sizeof(g_master.got) && g_master.got[k] != P1_REPLY(i - g_p1.leftovers)) got_replies = false;
    }
    check(got_replies, "and the cartridge got those replies, in order");
    check(!gblink_port_slave_lost(), "nothing lost on the board");
    g_cart.state = CART_OFFERING;

    /* Back to the Switch bridge: the port at 3.3 V, the line answered with nothing. */
    gblink_port_leave();
    world_until(g_us + 5000);
    check(!g_gblink.volts5, "leaving puts the port back at 3.3 V");
    check(g_gblink.passive && g_gblink.idle == 0xFF && g_gblink.queue_head == g_gblink.queue_tail,
          "and the GB-Link answers nothing (FF)");
    const unsigned slaves = g_cart.slaves;
    cart_receptionist();
    world_until(g_us + 200000);
    const unsigned masters = g_cart.masters;
    check(g_cart.slaves == slaves && g_cart.masters == masters, "a cartridge left at a receptionist is answered by nobody");

    printf("GB mode entries %u, cartridge made the slave %u times, the master %u times\n", g_gblink.mode_entries, g_cart.slaves,
           g_cart.masters);
    printf(g_failures ? "%d FAILED\n" : "all checks pass\n", g_failures);
    return g_failures ? 1 : 0;
}
