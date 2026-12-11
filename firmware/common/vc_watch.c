#include "vc_watch.h"

#include <stdio.h>

#include "sdkconfig.h"

#if CONFIG_UDS_LINK_PORT

#include "board_mode.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "gba_vcc.h"
#include "gbwrap.h"
#include "ldn_control.h"
#include "ldn_keys.h"
#include "ldn_wire.h"
#include "pico_link.h"
#define printf ldn_wire_printf

/* A client on the console chooses the board's mode itself: the bridge looks only once the console has been quiet this long. */
#define CONSOLE_QUIET_MS 10000
/* The stored key is looked at this often (it is read from flash). */
#define KEY_CHECK_US 2000000

/* The rooms gone to since the board powered up, oldest first. */
#define VISITED 8
#define VISITED_MAGIC 0x56435752u
static RTC_NOINIT_ATTR struct {
    uint32_t magic;
    uint32_t count;
    uint32_t network[VISITED];
} s_visited;

static volatile bool s_on;
static volatile bool s_heard;
static volatile uint32_t s_network;
static volatile uint8_t s_gen;
static bool s_gba;      /* a GBA game has used the link since the board started */
static bool s_key;
static int64_t s_key_us;
static bool s_shown;

static bool visited(uint32_t network)
{
    if (s_visited.magic != VISITED_MAGIC) return false;
    const uint32_t count = s_visited.count < VISITED ? s_visited.count : VISITED;
    for (uint32_t i = 0; i < count; ++i)
        if (s_visited.network[i] == network) return true;
    return false;
}

static void visit(uint32_t network)
{
    if (s_visited.magic != VISITED_MAGIC) {
        s_visited.magic = VISITED_MAGIC;
        s_visited.count = 0;
    }
    s_visited.network[s_visited.count++ % VISITED] = network;
}

void vc_watch_frame(const uint8_t *frame, size_t length)
{
    if (!s_on || s_heard || length < 24 || frame[0] != 0x80) return; /* beacons only */
    uint32_t network = 0;
    const int gen = gbwrap_ds_room(frame, length, &network);
    if (!gen || visited(network)) return;
    s_network = network;
    s_gen = (uint8_t)gen;
    s_heard = true;
}

/* The link could have a Game Boy on it: behind the GB-Link, or on this board's own link port with pin 1 not at a GBA game's 3.3 V.
   Not while a page carries the link. */
static bool game_boy_possible(void)
{
    if (pico_link_port() != PICO_PORT_UART) return false;
    if (pico_link_on_gblink()) return true;
    return pico_link_on_board() && gba_vcc_now() != GBA_VCC_GBA;
}

bool vc_watch_poll(bool idle)
{
    const int64_t now = esp_timer_get_time();
    if (!s_key_us || now - s_key_us >= KEY_CHECK_US) {
        s_key_us = now ? now : 1;
        s_key = ldn_keys_has_3ds();
    }
    const int64_t search = pico_link_gba_search_age_ms();
    if (!s_gba && (pico_link_gba_handshake() || (search >= 0 && search < INT64_MAX))) {
        s_gba = true;
        if (s_shown) printf("LDN_BRIDGE a GBA uses the link: no more looking for a 3DS's room\n");
    }
    s_on = idle && s_key && !s_gba && game_boy_possible() && ldn_control_console_age_ms() >= CONSOLE_QUIET_MS;
    if (!s_on) {
        s_heard = false;
        return false;
    }
    if (!s_shown) {
        s_shown = true;
        printf("LDN_BRIDGE also looking for a 3DS's Game Boy Virtual Console room until a GBA uses the link\n");
    }
    if (!s_heard) return true;
    const bool gblink = pico_link_on_gblink();
    printf("LDN_BRIDGE a 3DS's Gen %u Virtual Console room (network %08lx): the 3DS mode, with the Game Boy %s\n", (unsigned)s_gen,
           (unsigned long)s_network, gblink ? "behind the GB-Link" : "on the link port");
    visit(s_network);
    board_mode_restart_for_3ds_room(gblink);
}

#else

void vc_watch_frame(const uint8_t *frame, size_t length)
{
    (void)frame;
    (void)length;
}

bool vc_watch_poll(bool idle)
{
    (void)idle;
    return false;
}

#endif
