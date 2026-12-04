/* Copyright 2026 Gr3nSkyDragon. Licensed under GPLv3 or any later version.
 *
 * The Game Boy wrapper mode (see gbwrap.h). The join on the air below is mGBA's uds-air-radio.c and uds-joiner.c with this board's
 * radio (radio.h) in place of the USB link to it: the same scan, host choice, authentication, association, CCMP and replay check.
 */
#include "gbwrap.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"
#include "keys.h"
#include "linkport.h"
#include "radio.h"
#include "uds_host.h" /* GB-Link merge */
#include "uds_wire.h"

#include <mgba/internal/gb/sio/uds-ccmp.h>
#include <mgba/internal/gb/sio/uds-clock.h>
#include <mgba/internal/gb/sio/uds-room.h>
#include <mgba/internal/gb/sio/uds-session.h>
#include <mgba/internal/gb/sio/uds-wire.h>

#define TASK_STACK (32 * 1024) /* the join keeps 4 KB datagrams on the stack, a few deep */
#define TASK_PRIORITY 7
#define QUEUE_LENGTH 64
#define RX_RING_BYTES (32 * 1024)
#define STATS_MS 5000

/* The game: the first 11 characters of the cartridge header's title (0x134), as mGBA's game table keys them. */
#define TITLE_KEY 11
struct gb_game {
    const char *title;
    bool gen2;
    const char *name; /* on the board's screen */
};
static const struct gb_game kGames[] = {
    {"POKEMON RED", false, "PKMN RED"},  {"POKEMON BLU", false, "PKMN BLUE"},  {"POKEMON YEL", false, "PKMN YELLOW"},
    {"POKEMON_GLD", true, "PKMN GOLD"},  {"POKEMON_SLV", true, "PKMN SILVER"}, {"PM_CRYSTAL", true, "PKMN CRYSTAL"},
};
/* A cartridge whose header nobody can read (behind a real GB-Link, or GB_START's detect flag): the wire takes its generation from
 * its first sync (udsWireSetGeneration 0). */
static const struct gb_game kCartridge = {"", false, "GB CARTRIDGE"};
/* The name the 3DS is shown when no host gave one (the board on its own with a GB-Link). */
#if CONFIG_UDS_LINK_PORT
static const uint16_t kStandaloneName[UDS_NAME_WORDS] = {'G', 'B', 'L', 'i', 'n', 'k'}; /* GB-Link merge: the GB-Link board */
#else
static const uint16_t kStandaloneName[UDS_NAME_WORDS] = {'G', 'B', '-', 'L', 'i', 'n', 'k'};
#endif

/* Every Game Boy Virtual Console Pokemon network: the comm id is the title id plus 0x10 (Red 00171010, Gold 00172610, Silver
 * 00172710), so the Gen 1 titles share 00171xxx and the Gen 2 ones 00172xxx. Both are accepted whatever the cartridge is: a Gen 2
 * cartridge trades with a Gen 1 host through the Time Capsule. */
#define COMM_ID 0x00170000u
#define COMM_MASK 0xFFFFC000u

/* GB-Link merge: the generation of an international (English, German, French, Spanish, Italian) Virtual Console title's network, 0
 * for any other. The comm id is 0x0017xx10, xx from the title id (PokeUDS games/vc.py, Bl4ckSh4rk's title list): Red, Blue and Yellow
 * are 0x1710 to 0x171E, Gold, Silver and Crystal 0x1726 to 0x1734 (Blue hosts with Red's, Silver with Gold's). The Japanese titles
 * (0x170C to 0x170F, 0x1723 to 0x1725) and the Korean ones (0x1735, 0x1736) lay their names out otherwise, and their blocks are not
 * the ones the wire carries. */
static int vc_generation(uint32_t comm_id)
{
    if ((comm_id & 0xFF0000FFu) != 0x00000010u) return 0;
    const uint32_t title = (comm_id >> 8) & 0xFFFF;
    if (title >= 0x1710 && title <= 0x171E) return 1;
    if (title >= 0x1726 && title <= 0x1734) return 2;
    return 0;
}

/* The air, as mGBA's uds-air-radio.c. */
#define HOP_MS 400
#define HOST_SILENT_MS 6000
#define CLIENT_DATA_RATE 22 /* 11 Mbit/s, in 500 kbit/s units: the rate that worked for Azahar as a client */
#define MAX_HOSTS 8

/* The leave, as mGBA's uds-joiner.h. */
#define LEAVE_RESEND_MS 150
#define LEAVE_DELAY_MS 400
#define REJOIN_HOLD_MS 6000

static const uint8_t kChannels[3] = {1, 6, 11};
static const uint8_t kPassphrase[12] = {'T', 'R', 'L', '_', 'N', 'E', 'T', 'W', 'O', 'R', 'K', 0};

struct air_host {
    bool valid;
    uint8_t mac[6];
    uint8_t channel;
    uint32_t comm_id;
    uint32_t network_id;
    uint8_t id;
};

struct request {
    uint8_t type;
    uint8_t seq;
    uint8_t length;
    uint8_t data[72]; /* GB_START's 37, or a Pico frame (5 + up to 64) */
};
/* Requests of the board's own, beside the host's commands (uds_wire.h). */
#define GBWRAP_REQ_HOST 0xF1 /* a host said HELLO */

static gbwrap_send_t s_send;
static QueueHandle_t s_queue;
static RingbufHandle_t s_rx_ring;
static volatile bool s_active;

/* Everything below is owned by the wrapper task. */
static const struct gb_game *s_game;
static bool s_host;        /* started by a host's GB_START: it gets the state, the stats and (with the log flag) the log */
static bool s_host_claimed; /* a host has said HELLO since boot: the board no longer starts on its own */
static bool s_trace;
static uint32_t s_start_ms;
static uint32_t s_now;
static uint8_t s_mac[6];
static uint16_t s_name[UDS_NAME_WORDS];

static struct {
    uint8_t slot_key[16];
    struct air_host hosts[MAX_HOSTS];
    bool have_host;
    struct air_host host;
    uint8_t data_key[16];
    bool assoc_sent;
    uint64_t tx_packet_number;
    uint16_t tx_sequence;
    uint64_t last_rx_packet_number;
    bool have_rx_packet_number;
    uint32_t last_host_frame_ms;
    uint8_t channel;
    unsigned hop_index;
    uint32_t last_hop_ms;
    unsigned beacons_seen, frames_sent, frames_received, dropped_decrypt, dropped_replay, dropped_other, tx_failed;
} s_air;

static struct UDSRoom s_room;
/* The session and the large scratch buffers come from the heap when the 3DS side starts (gbwrap_init), so that a board running
 * GB-Link Switch LDN's side (bridge_mode.h) does not carry them. */
static struct UDSSession *s_session;
static struct {
    uint8_t datagram[UDS_BRIDGE_MAX_DATAGRAM]; /* air_deliver: only the wrapper task delivers, and never re-entrantly */
    uint8_t plain[UDS_BRIDGE_MAX_DATAGRAM];    /* air_receive */
    uint8_t frame[UDS_BRIDGE_MAX_DATAGRAM + UDS_DATA_OVERHEAD]; /* air_send */
} *s_buffers;
static bool s_session_active;
static uint32_t s_leave_start_ms;
static bool s_leave_resent;
static struct UDSWire s_wire;
static unsigned s_exchanges;
/* GB-Link merge: the board's own room (hosting_poll), with the leave handshake of a Gen 2 3DS that joined it. */
static struct {
    bool on;
    uint32_t leave_ms;
    bool leave_resent;
} s_hosting;
static void hosting_stop(void);

/* Who is on the other end of the cartridge's cable (GB_START flag bit 1, see uds_wire.h). XFER: the cartridge is the master and the
 * host sends each transfer it clocked. PICO: the cartridge sits behind a GB-Link Pico in Game Boy mode, which only clocks, so this
 * board drives the clock (uds-clock.c) and the Pico shifts each byte; the Pico is a real one or mGBA standing in for one, and either
 * way speaks the Pico's own frames (GB-Link GBLink-Firmware 2.2.7: serialLayer, gb.cpp, control.hpp). Firmware 1.9 on (the VC-Adapter board build), the Pico's job
 * can also be this board's own: a link port wired to its GPIOs (linkport.h), the same clock with the bytes shifted here. */
enum front { FRONT_XFER, FRONT_PICO };
static uint8_t s_front;
static struct UDSClock s_clock;

/* Where the Pico is. HOST: the host stands in for it (mGBA), or carries a real GB-Link's frames (uds-gblink-relay), inside GB_PICO.
 * PORT: there is no Pico; the board clocks its own link port. With nothing on USB the board starts on its own on the link port
 * (probe_port); a host's HELLO ends that and stops a wrapper running so, so that the host has the board. (Firmware 1.7 could also
 * start on its own with a GB-Link wired to its UART, as GB-Link's own ESP32 firmware has it; 1.8 dropped that.) */
enum pico_at {
    PICO_AT_HOST, /* the host stands in for it, inside GB_PICO */
    PICO_AT_PORT, /* no Pico: the link port on this board's GPIOs (CONFIG_UDS_LINK_PORT) */
};
static uint8_t s_pico_at;    /* where the running wrapper's Pico is */

#define PICO_SYNC0 0x47 /* 'G' */
#define PICO_SYNC1 0x42 /* 'B' */
#define PICO_CHANNEL_COMMAND 0x00
#define PICO_CHANNEL_DATA 0x01
#define PICO_CHANNEL_STATUS 0x02
#define PICO_MAX_PAYLOAD 64
#define PICO_CMD_SET_MODE 0x00 /* {mode} */
#define PICO_CMD_CANCEL 0x01
#define PICO_MODE_GB_LINK 0x02
#define PICO_CMD_SET_TIMING 0x30 /* {us between transfers:u24 LE, bytes per transfer:u8} */
#define PICO_STATUS_GB_MODE_ACTIVE 0xFF0A
#define PICO_STATUS_GB_SESSION_FINISHED 0xFF0C
#define PICO_SETUP_RESEND_US 500000
#define PICO_REPLY_TIMEOUT_US 250000
/* The waits after an exchange (uds-clock.h), in real time. mGBA's Local mode, where these were tested, counts them in emulated
 * cycles (105336, 8389 and 4194 at 8388608 a second: 12.6 ms, 1 ms, 0.5 ms) and adds 75 us for the UART; here the round trip to the
 * Pico comes on top: a few milliseconds through a PC that relays both USB ports (uds-gblink-relay), where each byte crosses USB four
 * times; on the board's own link port only the byte itself, with port_pace_us standing in for the rest. In idle, sync and menu the clock must reach the cartridge in every frame
 * (16.7 ms): a Gen 1 sync's last loop is ten frames of one 00 each that do not wait for the clock, and the wire counts all ten. So the
 * loop gap is what is left of Local's period after the measured round trip (its running average), never below the floor. */
#define PICO_LOOP_PERIOD_US 12557
#define PICO_GAP_LOOP_MIN_US 2000
#define PICO_GAP_ROLE_US 1000
#define PICO_CMD_SET_VOLTAGE_5V 0x41 /* a hardware command: an official GB-Link sets its link port's voltage in software (the DIY
                                        board's SW1 does it by hand); 5 V for a Game Boy, as GB-Link's web page sends for Gen 1 and 2 */
#define PICO_GAP_BYTE_US 500

static struct {
    bool running;           /* the Pico is in Game Boy mode: clock */
    bool awaiting;          /* a byte is out, its reply not back */
    enum UDSClockGap gap;   /* the wait after the byte that is out */
    int64_t setup_us;       /* when the mode was last asked for */
    int64_t sent_us;
    int64_t next_us;        /* when the next byte may go */
    unsigned timeouts, stray_replies, setups;
    uint32_t round_trips, round_trip_max_us; /* since the last report */
    uint32_t round_trip_avg_us;               /* running average, for the loop gap */
    uint64_t round_trip_sum_us;
    /* The frame being received (the Pico's serialLayer parser). */
    uint8_t rx_state, rx_channel;
    uint16_t rx_length, rx_pos;
    uint8_t rx[PICO_MAX_PAYLOAD];
} s_pico;

static uint8_t s_reported[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static uint32_t s_last_stats_ms;

/* The screen's copy (gbwrap_get_status), written by the wrapper task. */
static portMUX_TYPE s_status_lock = portMUX_INITIALIZER_UNLOCKED;
static gbwrap_status_t s_status;

#define RX_PER_PASS 4
#define SLOW_PASS_US 100000
static struct {
    uint32_t max_pass_us;
    uint32_t max_frame_us;
    uint32_t frames;
    uint32_t last_report_ms;
} s_timing;
static volatile uint32_t s_rx_dropped; /* frames the radio delivered while the queue was full */

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000) - s_start_ms;
}

static void logf_host(const char *format, ...)
{
    if (!s_host) { /* GB-Link merge (diagnosis, to be removed): on its own the board has no host; its notes go to the console */
        char note[256];
        va_list args;
        va_start(args, format);
        vsnprintf(note, sizeof(note), format, args);
        va_end(args);
        ESP_LOGW("gbwrap", "%s", note);
        return;
    }
    if (!s_trace) return;
    char line[256];
    va_list args;
    va_start(args, format);
    int length = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (length < 0) return;
    if ((size_t)length >= sizeof(line)) length = sizeof(line) - 1;
    s_send(UDS_EVT_LOG, 0, (const uint8_t *)line, (size_t)length);
}

static void send_status(uint8_t request_type, uint8_t seq, int32_t result)
{
    uint8_t payload[5] = {request_type};
    for (int i = 0; i < 4; ++i) payload[1 + i] = (uint8_t)((uint32_t)result >> (8 * i));
    s_send(UDS_EVT_STATUS, seq, payload, sizeof(payload));
}

/* The air ------------------------------------------------------------------------------------------------------------------ */

static bool group_address(const uint8_t *mac)
{
    return mac[0] & 1;
}

static void room_receive(const uint8_t *datagram, size_t size);

static void air_deliver(uint8_t type, uint8_t channel, const uint8_t *transmitter, const uint8_t *destination,
                        const uint8_t *data, size_t size)
{
    struct UDSRoomPacket packet;
    memset(&packet, 0, sizeof(packet));
    packet.type = type;
    packet.channel = channel;
    memcpy(packet.transmitter, transmitter, 6);
    memcpy(packet.destination, destination, 6);
    packet.data = data;
    packet.size = size;
    uint8_t *datagram = s_buffers->datagram;
    size_t length = udsRoomEncode(datagram, sizeof(s_buffers->datagram), &packet);
    if (length) {
        ++s_air.frames_received;
        room_receive(datagram, length);
    }
}

static void air_transmit(const uint8_t *frame, size_t size, uint8_t rate)
{
    if (radio_tx(frame, size, rate) == ESP_OK) {
        ++s_air.frames_sent;
    } else {
        ++s_air.tx_failed;
    }
}

static struct air_host *air_find_host(const uint8_t *mac)
{
    for (unsigned i = 0; i < MAX_HOSTS; ++i) {
        if (s_air.hosts[i].valid && !memcmp(s_air.hosts[i].mac, mac, 6)) return &s_air.hosts[i];
    }
    return NULL;
}

static void air_remember_host(const uint8_t *mac, uint8_t channel, const struct UDSRoomHost *info)
{
    struct air_host *host = air_find_host(mac);
    if (!host) {
        unsigned i;
        for (i = 0; i < MAX_HOSTS && s_air.hosts[i].valid; ++i) {
        }
        if (i == MAX_HOSTS) i = 0; /* the table is full of other hosts: replace the oldest slot */
        host = &s_air.hosts[i];
        memset(host, 0, sizeof(*host));
        host->valid = true;
        memcpy(host->mac, mac, 6);
    }
    host->channel = channel;
    host->comm_id = info->commId;
    host->network_id = info->networkId;
    host->id = info->id;
}

/* The room has sent its first frame to a host: tune to its channel, watch its address and make the data key. */
static bool air_choose_host(const uint8_t *mac)
{
    struct air_host *known = air_find_host(mac);
    if (!known) return false;
    hosting_stop(); /* GB-Link merge: a room of the cartridge's generation turned up before any 3DS joined the board's own */
    s_air.host = *known;
    s_air.have_host = true;
    s_air.assoc_sent = false;
    s_air.tx_packet_number = 1;
    s_air.tx_sequence = 0;
    s_air.have_rx_packet_number = false;
    s_air.last_host_frame_ms = s_now;
    udsCcmpDeriveKey(s_air.slot_key, kPassphrase, sizeof(kPassphrase), known->comm_id, known->network_id, known->mac, known->id,
                     s_air.data_key);
    if (s_air.channel != known->channel) {
        radio_set_channel(known->channel);
        s_air.channel = known->channel;
    }
    radio_set_watch(known->mac);
    logf_host("joining %02x:%02x:%02x:%02x:%02x:%02x on channel %u, comm id %08lx", known->mac[0], known->mac[1], known->mac[2],
              known->mac[3], known->mac[4], known->mac[5], known->channel, (unsigned long)known->comm_id);
    return true;
}

static void air_send_assoc_request(void)
{
    uint8_t body[30], frame[UDS_80211_HEADER + 30];
    udsBuildAssocRequestBody(body, s_air.host.network_id);
    size_t size = udsBuildMgmtFrame(frame, sizeof(frame), UDS_FC_ASSOC_REQUEST, s_mac, s_air.host.mac, s_air.host.mac,
                                    s_air.tx_sequence++, body, sizeof(body));
    if (size) air_transmit(frame, size, 0);
}

/* A frame from the radio: {channel, rssi, flags, mpdu}. */
static void air_rx(const uint8_t *event, size_t event_length)
{
    if (event_length < 3 + UDS_80211_HEADER) return;
    const uint8_t channel = event[0];
    const uint8_t *m = event + 3;
    const size_t length = event_length - 3;
    uint16_t frame_control = (uint16_t)(m[0] | (m[1] << 8));
    unsigned type = (frame_control >> 2) & 3, subtype = (frame_control >> 4) & 0xF;
    const uint8_t *a1 = &m[4], *a2 = &m[10];

    if (type == 0 && subtype == 8) { /* beacon */
        if (!memcmp(a2, s_mac, 6) || (s_hosting.on && s_session_active)) return; /* GB-Link merge: hosting, with a 3DS joined */
        struct UDSRoomHost info;
        memset(&info, 0, sizeof(info));
        if (length >= UDS_80211_HEADER + 12 && udsRoomParseBeacon(m + UDS_80211_HEADER, length - UDS_80211_HEADER, &info)) {
            ++s_air.beacons_seen;
            air_remember_host(a2, channel, &info);
            if (s_air.have_host && !memcmp(a2, s_air.host.mac, 6)) s_air.last_host_frame_ms = s_now;
            air_deliver(UDS_PACKET_BEACON, channel, a2, a1, m + UDS_80211_HEADER, length - UDS_80211_HEADER);
        }
        return;
    }
    if (s_hosting.on) { /* GB-Link merge: the board's own room takes the rest */
        uds_host_receive(m, length);
        return;
    }
    if (!s_air.have_host || memcmp(a2, s_air.host.mac, 6)) return; /* not from the host we are joining */
    if (memcmp(a1, s_mac, 6) && !group_address(a1)) return;         /* for someone else */
    s_air.last_host_frame_ms = s_now;
    const uint8_t *body = m + UDS_80211_HEADER;
    size_t body_length = length - UDS_80211_HEADER;

    if (type == 0) {
        if (subtype == 0xB && body_length >= 6) { /* authentication */
            air_deliver(UDS_PACKET_AUTH, channel, a2, a1, body, body_length);
            if (body[2] == 2 && !s_air.assoc_sent) { /* SEQ2: now the association request, which the room does not know about */
                s_air.assoc_sent = true;
                air_send_assoc_request();
            }
        } else if (subtype == 1 && body_length >= 6) { /* association response */
            air_deliver(UDS_PACKET_ASSOC_RESPONSE, channel, a2, a1, body, body_length);
        } else if (subtype == 0xC) { /* deauthentication */
            s_air.assoc_sent = false;
            air_deliver(UDS_PACKET_DEAUTH, channel, a2, a1, body, body_length);
        }
        return;
    }
    if (type == 2 && (frame_control & 0x4000)) { /* protected data */
        uint8_t *plain = s_buffers->plain;
        size_t plain_length = 0;
        struct UDSDataFrameInfo info;
        if (length > sizeof(s_buffers->plain) + UDS_DATA_OVERHEAD) {
            ++s_air.dropped_other;
            return;
        }
        if (!udsOpenDataFrame(s_air.data_key, m, length, plain, &plain_length, &info)) {
            ++s_air.dropped_decrypt;
            return;
        }
        /* The host retransmits what the board did not acknowledge: the retries repeat the packet number. */
        if (s_air.have_rx_packet_number && info.packetNumber <= s_air.last_rx_packet_number) {
            ++s_air.dropped_replay;
            return;
        }
        s_air.have_rx_packet_number = true;
        s_air.last_rx_packet_number = info.packetNumber;
        air_deliver(UDS_PACKET_DATA, channel, a2, a1, plain, plain_length);
        return;
    }
    ++s_air.dropped_other;
}

static void air_poll(void)
{
    if (s_hosting.on) return; /* GB-Link merge: the board's own room stays on its channel */
    if (s_air.have_host) {
        if (s_now - s_air.last_host_frame_ms > HOST_SILENT_MS) {
            s_air.have_host = false; /* the host is gone: scan again */
            radio_set_watch((const uint8_t[6]){0, 0, 0, 0, 0, 0});
            logf_host("the host went silent: scanning");
        }
    } else if (s_now - s_air.last_hop_ms >= HOP_MS) {
        s_air.hop_index = (s_air.hop_index + 1) % 3;
        s_air.channel = kChannels[s_air.hop_index];
        radio_set_channel(s_air.channel);
        s_air.last_hop_ms = s_now;
    }
}

/* A datagram from the room (uds-room.h form) goes out on the air. */
static void air_send(const uint8_t *datagram, size_t size)
{
    struct UDSRoomPacket packet;
    if (!udsRoomDecode(datagram, size, &packet)) return;
    if (packet.type == UDS_PACKET_AUTH) {
        if (!s_air.have_host || memcmp(s_air.host.mac, packet.destination, 6)) {
            if (!air_choose_host(packet.destination)) {
                ++s_air.dropped_other;
                return;
            }
        }
        uint8_t frame[UDS_80211_HEADER + 16];
        size_t length = udsBuildMgmtFrame(frame, sizeof(frame), UDS_FC_AUTH, s_mac, s_air.host.mac, s_air.host.mac,
                                          s_air.tx_sequence++, packet.data, packet.size > 16 ? 16 : packet.size);
        if (length) air_transmit(frame, length, 0);
        return;
    }
    if (packet.type == UDS_PACKET_DEAUTH) {
        /* Leaving the host, as a 3DS joiner does when its game leaves the room. */
        if (s_air.have_host) {
            uint8_t frame[UDS_80211_HEADER + 4];
            size_t length = udsBuildMgmtFrame(frame, sizeof(frame), UDS_FC_DEAUTH, s_mac, s_air.host.mac, s_air.host.mac,
                                              s_air.tx_sequence++, packet.data, packet.size > 2 ? 2 : packet.size);
            if (length) air_transmit(frame, length, 0);
        }
        return;
    }
    if (packet.type == UDS_PACKET_DATA && s_air.have_host) {
        uint8_t *frame = s_buffers->frame;
        size_t length = udsBuildDataFrame(frame, sizeof(s_buffers->frame), s_air.data_key, packet.data, packet.size, s_mac, s_air.host.mac,
                                          s_air.host.mac, UDS_DS_TO, s_air.tx_packet_number++, s_air.tx_sequence++);
        if (length) air_transmit(frame, length, CLIENT_DATA_RATE);
    }
}

/* The joiner, as mGBA's uds-joiner.c ---------------------------------------------------------------------------------------- */

static void room_send(void *context, const uint8_t *datagram, size_t size)
{
    (void)context;
    air_send(datagram, size);
}

static void session_send(void *context, const uint8_t *frame, size_t size)
{
    (void)context;
    if (s_hosting.on) { /* GB-Link merge: as host, to every node for a hello (Pia's prefix: 01, then the kind), else the joiner */
        uds_host_send_pia(frame, size, size > 1 && frame[1] == UDS_FRAME_HELLO);
        return;
    }
    udsRoomSendPia(&s_room, frame, size);
}

static void room_pia(void *context, const uint8_t *payload, size_t size)
{
    (void)context;
    if (s_session_active) udsSessionReceive(s_session, s_now, payload, size);
}

static void room_joined(void *context, const struct UDSRoomHost *host)
{
    (void)context;
    struct UDSSessionConfig config;
    memset(&config, 0, sizeof(config));
    /* The Pia connection id is random per session (2..255). The setup sequence values count from the low 32 bits of the 3DS
     * tick clock, which only has to look like one. */
    config.connectionId = 2 + rand() % 254;
    config.tickBase = 0x25C3B5D2F0ULL + ((uint64_t)(rand() & 0xFFFF) << 16);
    config.sequenceBase = (uint32_t)config.tickBase;
    memcpy(config.appData, host->appData, sizeof(config.appData));
    memcpy(config.name, s_name, sizeof(config.name));
    config.profileRole = 0x06;
    config.gameRoleFlags[0] = 0x01;
    config.gameRoleFlags[1] = 0x01;
    udsSessionInit(s_session, &config, session_send, NULL);
    udsSessionStart(s_session, s_now);
    s_session_active = true;
    logf_host("joined: node %u", (unsigned)host->nodeId);
}

static void room_receive(const uint8_t *datagram, size_t size)
{
    udsRoomReceive(&s_room, s_now, datagram, size);
}

static bool hosting_poll(void);

static void joiner_poll(void)
{
    udsRoomPoll(&s_room, s_now);
    if (hosting_poll()) return; /* GB-Link merge: the board's own room instead */
    if (udsWireGeneration(&s_wire) == 2 && s_session_active && s_session->hostLeaving) {
        /* The host's game is leaving the room. Its VC waits about five seconds for its partner's end-of-session record and then
         * closes the network: answer with ours (once more a moment later, in case the first is lost), then leave the network as a
         * 3DS joiner does. */
        if (!s_leave_start_ms) {
            s_leave_start_ms = s_now ? s_now : 1;
            udsSessionSendLeave(s_session, s_now);
        } else if (s_now - s_leave_start_ms >= LEAVE_RESEND_MS && !s_leave_resent) {
            s_leave_resent = true;
            udsSessionSendLeave(s_session, s_now);
        } else if (s_now - s_leave_start_ms >= LEAVE_DELAY_MS) {
            s_session_active = false;
            s_leave_start_ms = 0;
            s_leave_resent = false;
            udsRoomLeave(&s_room, s_now, REJOIN_HOLD_MS);
        }
    }
    if (s_session_active) {
        udsSessionPoll(s_session, s_now);
        if (s_session->state == UDS_STATE_CLOSED) {
            s_session_active = false;
            s_room.state = UDS_ROOM_SCAN; /* the host is gone: wait for the next beacon */
            logf_host("the session closed: scanning");
        }
    }
}

/* The cartridge side: the permanent slave's unit port is the session ------------------------------------------------------ */

static bool port_ready(void *context)
{
    (void)context;
    return s_session_active && s_session->state == UDS_STATE_JOINED &&
           (!s_hosting.on || udsSessionReadyToStart(s_session)); /* GB-Link merge: a host's Start waits for the system ack */
}

static bool port_queue(void *context, uint8_t byte)
{
    (void)context;
    return udsSessionQueueUnit(s_session, byte);
}

static void port_flush(void *context)
{
    (void)context;
    udsSessionFlush(s_session, s_now);
}

static bool port_pop(void *context, uint8_t *byte)
{
    (void)context;
    return udsSessionPopUnit(s_session, byte);
}

static bool port_peek(void *context, uint8_t *byte)
{
    (void)context;
    return udsSessionPeekUnit(s_session, byte);
}

static size_t port_waiting(void *context)
{
    (void)context;
    return udsSessionUnitsWaiting(s_session);
}

static void port_trace(void *context, const char *line)
{
    (void)context;
    logf_host("%s", line);
}

/* The cartridge behind a Pico: this board drives the clock (uds-clock.c) ----------------------------------------------------- */

static void clock_trace(void *context, const char *line)
{
    (void)context;
    logf_host("%s", line);
}

/* One frame to the Pico, inside GB_PICO to the host (mGBA standing in for a Pico, or the relay carrying it to a real one). The link
 * port has no Pico to tell anything. */
static void pico_send(uint8_t channel, const uint8_t *payload, size_t length)
{
    uint8_t frame[5 + PICO_MAX_PAYLOAD];
    if (s_pico_at != PICO_AT_HOST || length > PICO_MAX_PAYLOAD) return;
    frame[0] = PICO_SYNC0;
    frame[1] = PICO_SYNC1;
    frame[2] = channel;
    frame[3] = (uint8_t)length;
    frame[4] = (uint8_t)(length >> 8);
    if (length) memcpy(frame + 5, payload, length);
    s_send(UDS_EVT_GB_PICO, 0, frame, 5 + length);
}

/* The board may start on its own: the link port is set up, no host has claimed the board and the 3DS key is stored. */
static bool standalone_allowed(void)
{
    return linkport_enabled() && !s_host_claimed && keys_present(UDS_KEY_SLOT_DATA);
}

/* The link port has no round trip of its own: it waits the one the GB-Link gaps were measured with (CONFIG_UDS_LINK_PORT_PACE_US). */
static int64_t port_pace_us(void)
{
#if CONFIG_UDS_LINK_PORT
    if (s_pico_at == PICO_AT_PORT) return CONFIG_UDS_LINK_PORT_PACE_US;
#endif
    return 0;
}

static int64_t gap_us(enum UDSClockGap gap)
{
    switch (gap) {
    case UDS_CLOCK_GAP_ROLE: return PICO_GAP_ROLE_US + port_pace_us();
    case UDS_CLOCK_GAP_BYTE: return PICO_GAP_BYTE_US + port_pace_us();
    case UDS_CLOCK_GAP_LOOP:
    default: {
        const int64_t gap = PICO_LOOP_PERIOD_US - (int64_t)s_pico.round_trip_avg_us;
        return gap < PICO_GAP_LOOP_MIN_US ? PICO_GAP_LOOP_MIN_US : gap;
    }
    }
}

/* The byte that was out came back (or was given up on): the clock's rules take it, and the next waits its gap. */
static void pico_exchanged(uint8_t reply)
{
    const uint32_t round_trip_us = (uint32_t)(esp_timer_get_time() - s_pico.sent_us);
    ++s_pico.round_trips;
    s_pico.round_trip_sum_us += round_trip_us;
    if (round_trip_us > s_pico.round_trip_max_us) s_pico.round_trip_max_us = round_trip_us;
    if (round_trip_us < PICO_REPLY_TIMEOUT_US) { /* a byte given up on is not a round trip */
        s_pico.round_trip_avg_us = s_pico.round_trip_avg_us ? (s_pico.round_trip_avg_us * 7 + round_trip_us) / 8 : round_trip_us;
    }
    s_pico.awaiting = false;
    udsClockExchanged(&s_clock, s_now, reply);
    ++s_exchanges;
    s_pico.next_us = esp_timer_get_time() + gap_us(s_pico.gap);
}

static void pico_frame(uint8_t channel, const uint8_t *payload, size_t length)
{
    if (!s_active || s_front != FRONT_PICO || s_pico_at != PICO_AT_HOST) {
        return; /* only a wrapper whose Pico is the host's takes its frames */
    }
    if (channel == PICO_CHANNEL_STATUS && length >= 2) {
        const uint16_t status = (uint16_t)(payload[0] | (payload[1] << 8));
        if (status == PICO_STATUS_GB_MODE_ACTIVE && !s_pico.running) {
            /* The Pico waits 1 ms after each byte before it answers unless told otherwise: the gaps are this board's (uds-clock.h). */
            const uint8_t timing[5] = {PICO_CMD_SET_TIMING, 0, 0, 0, 1};
            pico_send(PICO_CHANNEL_COMMAND, timing, sizeof(timing));
            s_pico.running = true;
            s_pico.awaiting = false;
            s_pico.next_us = esp_timer_get_time();
            logf_host("pico: Game Boy mode active; clocking");
        } else if (status == PICO_STATUS_GB_SESSION_FINISHED && s_pico.running) {
            s_pico.running = false;
            s_pico.setup_us = 0;
            logf_host("pico: it left Game Boy mode; asking again");
        }
        return;
    }
    if (channel == PICO_CHANNEL_DATA && length >= 1) {
        if (s_pico.awaiting) {
            pico_exchanged(payload[0]); /* one byte goes out at a time */
        } else {
            ++s_pico.stray_replies;
        }
    }
}

/* The Pico's frames, byte by byte as its own serialLayer parses them, so that they may arrive in any pieces (the relay forwards what
 * the GB-Link's serial port gave it). */
static void pico_feed(uint8_t b)
{
    switch (s_pico.rx_state) {
    case 0:
        if (b == PICO_SYNC0) s_pico.rx_state = 1;
        break;
    case 1:
        if (b == PICO_SYNC1) s_pico.rx_state = 2;
        else if (b != PICO_SYNC0) s_pico.rx_state = 0;
        break;
    case 2:
        s_pico.rx_channel = b;
        s_pico.rx_state = 3;
        break;
    case 3:
        s_pico.rx_length = b;
        s_pico.rx_state = 4;
        break;
    case 4:
        s_pico.rx_length |= (uint16_t)(b << 8);
        s_pico.rx_pos = 0;
        if (s_pico.rx_length > PICO_MAX_PAYLOAD) {
            s_pico.rx_state = 0; /* oversized: resynchronize */
        } else if (!s_pico.rx_length) {
            pico_frame(s_pico.rx_channel, s_pico.rx, 0);
            s_pico.rx_state = 0;
        } else {
            s_pico.rx_state = 5;
        }
        break;
    default:
        s_pico.rx[s_pico.rx_pos++] = b;
        if (s_pico.rx_pos >= s_pico.rx_length) {
            pico_frame(s_pico.rx_channel, s_pico.rx, s_pico.rx_length);
            s_pico.rx_state = 0;
        }
        break;
    }
}

/* GB_PICO {Pico frame} from the host. */
static void pico_receive(const struct request *request)
{
    if (!s_active) return;
    for (uint8_t i = 0; i < request->length; ++i) pico_feed(request->data[i]);
}

/* Each pass: until the Pico is in Game Boy mode ask for it; then one byte at a time, each after the gap the last one chose. */
static void pico_poll(void)
{
    const int64_t now_us = esp_timer_get_time();
    if (!s_pico.running) {
        if (!s_pico.setup_us || now_us - s_pico.setup_us >= PICO_SETUP_RESEND_US) {
            const uint8_t voltage[1] = {PICO_CMD_SET_VOLTAGE_5V};
            const uint8_t mode[2] = {PICO_CMD_SET_MODE, PICO_MODE_GB_LINK};
            pico_send(PICO_CHANNEL_COMMAND, voltage, sizeof(voltage));
            pico_send(PICO_CHANNEL_COMMAND, mode, sizeof(mode));
            s_pico.setup_us = now_us;
            if (++s_pico.setups == 1) logf_host("pico: asking for Game Boy mode");
        }
        return;
    }
    if (s_pico.awaiting) {
        if (now_us - s_pico.sent_us > PICO_REPLY_TIMEOUT_US) {
            ++s_pico.timeouts;
            logf_host("pico: no reply to a byte in %d ms (%u so far): taken as FF, nobody shifted", (int)(PICO_REPLY_TIMEOUT_US / 1000),
                      s_pico.timeouts);
            pico_exchanged(0xFF);
        }
        return;
    }
    if (s_wire.phase == UDS_WIRE_DOWN || now_us < s_pico.next_us) return;
    s_pico.gap = udsClockGap(&s_clock);
    uint8_t byte;
    if (!udsClockPrepare(&s_clock, s_now, &byte)) return; /* the mail hold: look again on the next pass */
    pico_send(PICO_CHANNEL_DATA, &byte, 1);
    s_pico.awaiting = true;
    s_pico.sent_us = now_us;
}

/* The link port on this board's GPIOs (linkport.h) in the Pico's place: the same clock, each byte shifted here and its reply there at
 * once (a byte takes a few tens of microseconds, linkport.c; port_pace_us stands in for the GB-Link's round trip). Before each byte the
 * clock line is watched for one bit: a cartridge that clocks a byte itself (choosing roles, it may try to be the master) is left to
 * finish. A line low for longer is stuck (nothing on the port, or a console switched off) and is clocked anyway: between bytes the
 * lines are open drain, and they are driven both ways only for the tens of microseconds of a byte. With a sense pin the port's VCC is watched too: no
 * console, or a GBA game (3.3 V), and nothing is clocked; on its own the board stops when the console has been gone a while. */
#define PORT_BUSY_STUCK_US 20000
#define PORT_POWER_EVERY_US 250000
#define PORT_POWER_GONE_US 3000000

static struct {
    int64_t busy_since_us;  /* the clock line was found low (0: it was not) */
    unsigned busy, stuck;   /* bytes of the other side's own waited for; lines stuck low clocked anyway */
    int64_t power_us;       /* when the VCC was last read */
    int64_t power_lost_us;  /* since when no Game Boy has been there (0: one is) */
    uint8_t power;          /* enum linkport_power, last read */
} s_port;

static const char *power_text(enum linkport_power power)
{
    switch (power) {
    case LINKPORT_POWER_OFF: return "nothing there (or the console is off)";
    case LINKPORT_POWER_GBA: return "a GBA game (3.3 V): not clocking";
    case LINKPORT_POWER_GB: return "a Game Boy (5 V)";
    case LINKPORT_POWER_UNKNOWN:
    default: return "no sense pin: taken as a Game Boy";
    }
}

/* Reads the port's VCC now and then. True while a Game Boy (or, with no sense pin, presumably one) is on the port. */
static bool port_watch_power(int64_t now_us)
{
    if (!s_port.power_us || now_us - s_port.power_us >= PORT_POWER_EVERY_US) {
        s_port.power_us = now_us;
        uint32_t mv;
        const enum linkport_power power = linkport_power(&mv);
        if (power != s_port.power) {
            s_port.power = (uint8_t)power;
            logf_host("port: %s (%lu mV)", power_text(power), (unsigned long)mv);
        }
    }
    const bool present = s_port.power == LINKPORT_POWER_GB || s_port.power == LINKPORT_POWER_UNKNOWN;
    if (present) {
        s_port.power_lost_us = 0;
    } else if (!s_port.power_lost_us) {
        s_port.power_lost_us = now_us;
    }
    return present;
}

/* GB-Link merge: the cartridge first. On its own on the link port the board answers the cartridge's receptionist itself, with no room
 * and the radio off, so that a cartridge is never told it has no partner while the other side is still on its way. The handshake
 * starts the radio; the cartridge's "Please wait" byte tells its generation ($60 Gen 1, $61 Gen 2, the Time Capsule's receptionist
 * too: pret engine/link/cable_club_npc.asm, CheckLinkTimeout_Receptionist), and only then is a room joined: one of that generation,
 * or after CART_FIRST_OTHER_GEN_MS one of the other (a Time Capsule trade).
 * The receptionist gives "Please wait" a timer that the cartridge counts down by itself, once a frame, whatever the cable sends, so
 * the board answers it in time: a Gen 1 cartridge at once, a Gen 2 cartridge by its room (CART_FIRST_ROOM_WAIT_MS). Once that
 * sync has passed the cartridge clears its timer, and it waits as long as it takes for its partner's choice: Gen 1 shows its link
 * menu (Trade Center, Colosseum), Gen 2 stays at "Please wait" (CheckBothSelectedSameRoom), or in the Time Capsule's
 * EnterTimeCapsule. Neither goes on before a byte in the D range comes back, and
 * the board sends none until a session is up. Then the wire is told the handshake and the sync as they happened, runs the 3DS's
 * side of the sync by itself as it does for every sync, and takes the cartridge's next menu byte from there.
 * Until a session is up the wire is DOWN and these exchanges are the board's own: 01 on every clock until the generation is known
 * (a cartridge at its receptionist takes it as a master's offer, answers 02 and is the slave from then on), its answer after. */
#define CART_FIRST_OTHER_GEN_MS 4000
/* The cartridge loads its sync byte once a frame, so a real one comes again within a frame or two. */
#define CART_FIRST_SYNC_AGAIN_MS 200
/* A Gen 2 cartridge sends $61 at all three receptionists, and its partner's answer decides: the Time Capsule goes on only with a
 * Gen 1 partner's $60, the Trade Center and the Colosseum only with a Gen 2 partner's $61 (pret maps/Pokecenter2F.asm, the
 * nybble in wOtherPlayerLinkMode). So the board answers with the generation of the room it is about to join, and waits this long
 * for one, holding the answer back; the cartridge gives up after some fifteen seconds (Link_CheckCommunicationError). With no room
 * by then the answer is $61, and only a Gen 2 room is joined after it. A Gen 1 cartridge is answered $60 at once: its receptionists
 * take either. */
#define CART_FIRST_ROOM_WAIT_MS 10000
/* After a session, a cartridge still waiting for a partner answers its sync or a byte in the D range; one that answers neither for
 * this long has left the Cable Club, and the wrapper starts over: the radio off until the cartridge is at a receptionist again. */
#define CART_FIRST_LEFT_MS 2000

static struct {
    bool on;          /* this wrapper waits for the cartridge (on its own, on the link port) */
    bool answered;    /* the cartridge answered 02 (or was found in its sync) */
    bool radio;       /* the radio is started */
    uint8_t gen;      /* 0 until the cartridge's sync tells */
    uint32_t gen_ms;  /* when it told */
    uint8_t sync;     /* the last sync byte seen, which counts once it comes again */
    uint32_t sync_ms; /* when it was seen */
    uint8_t menu;     /* the cartridge's last byte in the D range while it waits: its menu selection (Gen 1) or its room (Gen 2) */
    bool replayed;    /* its sync was told to the wire (cart_first_replay); the menu byte goes in once the 3DS's side is done */
    uint8_t answer;   /* what the board answers its sync with: 0 while a Gen 2 cartridge waits for a room to decide */
    bool linked;      /* a session has carried its link (cart_first_replay) */
    uint32_t seen_ms; /* when it was last seen at a receptionist (its sync, a byte in the D range) or linked */
    bool left;        /* it left the Cable Club after its sync: the wrapper starts over (watch_standalone_port) */
} s_cf;

static uint8_t cart_first_gen_of(uint8_t answer)
{
    return answer == 0x60 ? 1 : 2;
}

/* Which beacons a wrapper waiting for its cartridge joins: none before the generation is known, then that generation's, or after
   CART_FIRST_OTHER_GEN_MS the other's. For a Gen 2 cartridge the first of them decides the answer (CART_FIRST_ROOM_WAIT_MS), and a
   room is joined once the answer is its generation's and the cartridge waits for its partner's choice. */
static bool cart_first_accept(void *context, const struct UDSRoomHost *host)
{
    (void)context;
    const int gen = vc_generation(host->commId);
    if (!gen || !s_cf.gen) return false;
    if (gen != s_cf.gen && s_now - s_cf.gen_ms < CART_FIRST_OTHER_GEN_MS) return false;
    if (s_cf.gen == 1) return true;
    if (!s_cf.answer) {
        s_cf.answer = gen == 1 ? 0x60 : 0x61;
        logf_host("cartridge: a Gen %d room; its sync is answered %02X (%s)", gen, s_cf.answer,
                  gen == 1 ? "the Time Capsule" : "the Trade Center, the Colosseum");
    }
    return gen == cart_first_gen_of(s_cf.answer) && s_cf.menu;
}

static void cart_first_radio(void)
{
    if (s_cf.radio) return;
    const esp_err_t err = radio_start(s_air.channel, s_mac, true);
    if (err != ESP_OK) {
        logf_host("the radio cannot start: %s", esp_err_to_name(err));
        return;
    }
    s_cf.radio = true;
    s_air.last_hop_ms = s_now;
    logf_host("cartridge: its receptionist was answered; the radio is on");
}

static uint8_t cart_first_sync_byte(void)
{
    return s_cf.gen == 2 ? 0x61 : 0x60;
}

/* The cartridge clocked its own offer and took the slave's part from the board's answer (linkport_answer): it is at the start of a
   receptionist's talk. One that had told its generation already has started over (a soft reset, say), and will sync again. */
static void cart_first_offered(void)
{
    if (s_cf.gen) {
        s_cf.gen = 0;
        s_cf.sync = 0;
        s_cf.menu = 0;
        s_cf.answer = 0;
        logf_host("cartridge: at a receptionist again; waiting for its sync");
    }
    logf_host("cartridge: its own offer was answered");
    s_cf.answered = true;
    cart_first_radio();
}

static void cart_first_clock(void)
{
    uint8_t offer;
    if (linkport_answer_taken(&offer) && offer == 0x01) cart_first_offered();
    const uint8_t reply = linkport_exchange(!s_cf.gen ? 0x01 : s_cf.answer ? s_cf.answer : UDS_WIRE_NO_DATA);
    s_pico.next_us = esp_timer_get_time() + gap_us(UDS_CLOCK_GAP_ROLE);
    if (s_cf.gen) {
        if ((reply & 0xF0) == 0xD0) s_cf.menu = reply;
        if ((reply & 0xF0) == 0xD0 || (reply & 0xF0) == 0x60) {
            s_cf.seen_ms = s_now;
        } else if (s_now - s_cf.seen_ms >= CART_FIRST_LEFT_MS && !s_cf.left) {
            s_cf.left = true;
            logf_host("cartridge: it has left the Cable Club; waiting for it at a receptionist again, the radio off");
        }
        if (!s_cf.answer && s_now - s_cf.gen_ms >= CART_FIRST_ROOM_WAIT_MS) {
            s_cf.answer = 0x61;
            logf_host("cartridge: no room yet; its sync is answered 61 (the Trade Center, the Colosseum), only Gen 2 rooms now");
        }
        return;
    }
    if (reply == 0x02) {
        if (!s_cf.answered) logf_host("cartridge: it answered the board's offer");
        s_cf.answered = true;
        cart_first_radio();
        return;
    }
    /* At a receptionist the sync is $60 or $61 and nothing else. A clock that comes before the cartridge has re-armed reads the
       line's last bit first and the cartridge's byte shifted after it (its FE as 7F), so a byte counts only when it comes again. */
    if (reply != 0x60 && reply != 0x61) return;
    const bool again = reply == s_cf.sync && s_now - s_cf.sync_ms < CART_FIRST_SYNC_AGAIN_MS;
    s_cf.sync = reply;
    s_cf.sync_ms = s_now;
    if (!again) return;
    s_cf.answered = true;
    cart_first_radio();
    if (s_cf.gen) return;
    s_cf.gen = reply == 0x61 ? 2 : 1;
    s_cf.gen_ms = s_now;
    s_cf.seen_ms = s_now;
    if (s_cf.gen == 1) s_cf.answer = 0x60;
    udsWireSetGeneration(&s_wire, s_cf.gen);
    logf_host("cartridge: Gen %u (its sync %02X); looking for a room", s_cf.gen, reply);
}

/* A session is up, and the cartridge passed its "Please wait" with the board long before: the wire gets the handshake, the zero byte
   after it and the sync's first and last loops as the cartridge made them, and is left at the end of the sync waiting for the 3DS's
   side of it. The cartridge is answered FE meanwhile and goes on waiting where it is. */
static void cart_first_replay(void)
{
    udsWireExchanged(&s_wire, s_now, 0x01);
    udsWireExchanged(&s_wire, s_now, 0x00);
    udsWireExchanged(&s_wire, s_now, cart_first_sync_byte());
    for (int i = 0; i < UDS_WIRE_LOOP3_ZEROS; ++i) udsWireExchanged(&s_wire, s_now, 0x00);
    s_cf.replayed = true;
    s_cf.linked = true;
    logf_host("cartridge: its sync was answered by the board; the 3DS's side of it runs now");
}

/* The 3DS's side of the replayed sync is done. The cartridge goes on the moment any byte in the D range reaches it, and the next clock
   would give it the 3DS's choice; the wire takes the cartridge's own choice only from an exchange whose reply carries it, and a reply
   of FE there (the cartridge between two of its exchanges) let the cartridge walk on while the 3DS never got its choice. So the wire is
   given the cartridge's menu byte first, from the waiting: the menu begins with it and the 3DS gets it, as in any menu. */
static void cart_first_menu(void)
{
    s_cf.replayed = false;
    if (!s_cf.menu) return;
    udsWireExchanged(&s_wire, s_now, s_cf.menu);
    logf_host("cartridge: its choice %02X goes to the 3DS", s_cf.menu);
}

/* GB-Link merge: the board's own room. A cartridge that has waited CART_FIRST_ROOM_WAIT_MS at its receptionist with no room of its
   generation gets one: the board hosts a Virtual Console room on channel 6 under its own name, as a retail 3DS hosts (uds_host.h),
   and a 3DS joins it with Join in the Virtual Console's link menu. A Gen 1 cartridge's room is Red's, a Gen 2 cartridge's Gold's
   (English; Blue and Silver share their comm ids). Until a 3DS joins, a room of the cartridge's generation on channel 6 is still
   joined instead. The Pia session is the joiner's turned around (uds-session.h, host), and the cartridge's side is the same but for
   the first unit: a host's is EF, its Start, and it goes once the 3DS has acked the host's system data (port_ready). */
#define HOST_CHANNEL 6
#define HOST_COMM_GEN1 0x00171010u /* Red, English */
#define HOST_COMM_GEN2 0x00172610u /* Gold, English */
#define HOST_FIRST_UNIT 0xEF

static void hosting_transmit(const uint8_t *frame, size_t size, uint8_t rate)
{
    air_transmit(frame, size, rate);
}

static void hosting_beacon(const uint8_t *frame, size_t size)
{
    radio_set_beacon(frame, size);
}

static void hosting_note(const char *text)
{
    logf_host("%s", text);
}

/* A 3DS has its node id: the host's side of the Pia session starts, with a hello. */
static void hosting_joined(void)
{
    struct UDSSessionConfig config;
    memset(&config, 0, sizeof(config));
    config.host = true;
    config.connectionId = 2 + rand() % 254;
    config.tickBase = 0x25C3B5D2F0ULL + ((uint64_t)(rand() & 0xFFFF) << 16);
    config.sequenceBase = (uint32_t)config.tickBase;
    memcpy(config.appData, uds_host_app_data(), sizeof(config.appData));
    memcpy(config.name, s_name, sizeof(config.name));
    config.profileRole = 0x01;
    config.unitValue = esp_random() | 1;
    udsSessionInit(s_session, &config, session_send, NULL);
    udsSessionStart(s_session, s_now);
    s_session_active = true;
    s_hosting.leave_ms = 0;
    s_hosting.leave_resent = false;
}

static void hosting_left(void)
{
    s_session_active = false;
}

static void hosting_pia(const uint8_t *payload, size_t size)
{
    ++s_air.frames_received;
    if (s_session_active) udsSessionReceive(s_session, s_now, payload, size);
}

static void hosting_start(void)
{
    static const struct uds_host_hooks hooks = {
        .transmit = hosting_transmit,
        .set_beacon = hosting_beacon,
        .joined = hosting_joined,
        .left = hosting_left,
        .pia = hosting_pia,
        .note = hosting_note,
    };
    const uint8_t gen = cart_first_gen_of(s_cf.answer);
    if (radio_set_channel(HOST_CHANNEL) != ESP_OK) return;
    s_air.channel = HOST_CHANNEL;
    s_air.have_host = false;
    radio_set_watch((const uint8_t[6]){0, 0, 0, 0, 0, 0});
    struct uds_host_network network = {
        .channel = HOST_CHANNEL,
        .comm_id = gen == 1 ? HOST_COMM_GEN1 : HOST_COMM_GEN2,
        .passphrase = kPassphrase,
        .passphrase_length = sizeof(kPassphrase),
        .slot_key = s_air.slot_key,
    };
    memcpy(network.mac, s_mac, sizeof(network.mac));
    memcpy(network.name, s_name, sizeof(network.name));
    uds_host_start(&network, &hooks);
    if (!uds_host_running()) return;
    s_hosting.on = true;
    udsCableSetFirstUnit(&s_wire.cable, HOST_FIRST_UNIT);
    logf_host("cartridge: no room found; the board hosts a Gen %u room", gen);
}

static void hosting_stop(void)
{
    if (!s_hosting.on) return;
    uds_host_stop();
    memset(&s_hosting, 0, sizeof(s_hosting));
    s_session_active = false;
    udsCableSetFirstUnit(&s_wire.cable, UDS_CABLE_FIRST_UNIT);
    s_air.last_hop_ms = s_now;
}

/* Starts the board's own room when the cartridge has waited long enough, then runs its session. True while the board hosts. */
static bool hosting_poll(void)
{
    if (!s_hosting.on) {
        if (!s_cf.on || !s_cf.radio || s_cf.linked || !s_cf.gen || !s_cf.answer || (s_cf.gen == 2 && !s_cf.menu)) return false;
        if (s_room.state != UDS_ROOM_SCAN || s_session_active || s_now - s_cf.gen_ms < CART_FIRST_ROOM_WAIT_MS) return false;
        hosting_start();
        return s_hosting.on;
    }
    if (!s_session_active) {
        if (s_cf.gen) return true;
        hosting_stop(); /* the cartridge is at a receptionist again, and tells its generation anew */
        logf_host("cartridge: the board's room is closed");
        return false;
    }
    if (udsWireGeneration(&s_wire) == 2 && s_session->hostLeaving) {
        /* The 3DS's game leaves the room: the board answers with its own end-of-session record, as the joiner's side does. */
        if (!s_hosting.leave_ms) {
            s_hosting.leave_ms = s_now ? s_now : 1;
            udsSessionSendLeave(s_session, s_now);
        } else if (!s_hosting.leave_resent && s_now - s_hosting.leave_ms >= LEAVE_RESEND_MS) {
            s_hosting.leave_resent = true;
            udsSessionSendLeave(s_session, s_now);
        }
    }
    udsSessionPoll(s_session, s_now);
    if (s_session->state == UDS_STATE_CLOSED) {
        s_session_active = false;
        uds_host_drop();
        logf_host("the session closed; the board's room waits for a 3DS again");
    }
    return true;
}

static void port_poll(void)
{
    const int64_t now_us = esp_timer_get_time();
    if (!port_watch_power(now_us)) return;
    const bool cart_first = s_cf.on && s_wire.phase == UDS_WIRE_DOWN && !port_ready(NULL); /* GB-Link merge */
    if (s_cf.on) linkport_answer(cart_first ? 0x01 : -1); /* GB-Link merge: while it waits, the cartridge's own offers are answered */
    if (s_cf.linked && !cart_first) s_cf.seen_ms = s_now; /* GB-Link merge: with its partner (cart_first_clock) */
    if (s_cf.on && s_cf.gen && s_wire.phase == UDS_WIRE_ROLE) { /* GB-Link merge */
        cart_first_replay();
        return;
    }
    if (s_cf.replayed) { /* GB-Link merge */
        if (s_wire.phase != UDS_WIRE_SYNC) s_cf.replayed = false;
        else if (s_wire.syncPart == UDS_WIRE_SYNC_DONE && s_wire.syncDone) cart_first_menu();
    }
    if ((s_wire.phase == UDS_WIRE_DOWN && !cart_first) || now_us < s_pico.next_us) return;
    if (linkport_clock_busy()) {
        if (!s_port.busy_since_us) {
            s_port.busy_since_us = now_us;
            ++s_port.busy;
        }
        if (now_us - s_port.busy_since_us < PORT_BUSY_STUCK_US) return;
        ++s_port.stuck;
    }
    s_port.busy_since_us = 0;
    if (cart_first) {
        cart_first_clock(); /* GB-Link merge */
        return;
    }
    s_pico.gap = udsClockGap(&s_clock);
    uint8_t byte;
    if (!udsClockPrepare(&s_clock, s_now, &byte)) return; /* the mail hold: look again on the next pass */
    s_pico.sent_us = esp_timer_get_time();
    const uint8_t reply = linkport_exchange(byte);
    if (s_cf.replayed && (reply & 0xF0) == 0xD0) s_cf.menu = reply; /* GB-Link merge: still waiting, as it was (cart_first_menu) */
    pico_exchanged(reply);
}

/* The task --------------------------------------------------------------------------------------------------------------- */

static uint8_t stage(void)
{
    if (s_cf.on && !s_cf.radio) return GBWRAP_WAITING; /* GB-Link merge */
    if (s_cf.on && !s_cf.gen) return GBWRAP_ANSWERED;
    if (s_hosting.on && !s_session_active) return GBWRAP_HOSTING; /* GB-Link merge */
    if (!s_hosting.on) switch (s_room.state) { /* GB-Link merge: !s_hosting.on */
    case UDS_ROOM_SCAN: return GBWRAP_SCANNING;
    case UDS_ROOM_AUTH:
    case UDS_ROOM_EAPOL: return GBWRAP_JOINING;
    case UDS_ROOM_JOINED: break;
    }
    if (!s_session_active) return GBWRAP_JOINED;
    switch (s_session->state) {
    case UDS_STATE_IDLE:
    case UDS_STATE_SETUP: return GBWRAP_SETUP;
    case UDS_STATE_CLOSED: return GBWRAP_CLOSED;
    case UDS_STATE_JOINED: break;
    }
    switch (s_wire.phase) {
    case UDS_WIRE_DOWN: return GBWRAP_CABLE_DOWN;
    case UDS_WIRE_ROLE: return GBWRAP_ROLES;
    case UDS_WIRE_IDLE: return GBWRAP_LINKED;
    case UDS_WIRE_SYNC: return GBWRAP_SYNC;
    case UDS_WIRE_MENU: return GBWRAP_MENU;
    case UDS_WIRE_PASS: return GBWRAP_DATA;
    }
    return GBWRAP_CABLE_DOWN;
}

static void publish_status(bool active)
{
    gbwrap_status_t status = {.active = active};
    if (active) {
        status.gen = (uint8_t)udsWireGeneration(&s_wire); /* 0 until a cartridge whose generation was not given has told it */
        status.channel = s_air.channel;
        status.stage = stage();
        status.frames_sent = s_air.frames_sent;
        status.frames_received = s_air.frames_received;
        if (s_game) strncpy(status.title, s_game->name, sizeof(status.title) - 1);
    }
    portENTER_CRITICAL(&s_status_lock);
    s_status = status;
    portEXIT_CRITICAL(&s_status_lock);
}

static void report_state(void)
{
    publish_status(true);
    if (!s_host) return; /* on its own the board has nobody to tell (a write with no host reading would hold the task) */
    uint8_t state[5] = {(uint8_t)s_room.state, s_session_active ? (uint8_t)s_session->state : 0xFF, (uint8_t)s_wire.phase,
                        (uint8_t)udsWireGeneration(&s_wire), s_air.channel};
    if (memcmp(state, s_reported, sizeof(state))) {
        memcpy(s_reported, state, sizeof(state));
        s_send(UDS_EVT_GB_STATE, 0, state, sizeof(state));
    }
    if (s_now - s_last_stats_ms >= STATS_MS) {
        s_last_stats_ms = s_now;
        const uint32_t values[10] = {s_air.beacons_seen,    s_air.frames_sent,     s_air.frames_received, s_air.dropped_decrypt,
                                     s_air.dropped_replay,  s_air.dropped_other,   s_air.tx_failed,       s_wire.sentUnits,
                                     s_wire.recvUnits,      s_exchanges};
        uint8_t payload[40];
        for (int i = 0; i < 10; ++i)
            for (int b = 0; b < 4; ++b) payload[i * 4 + b] = (uint8_t)(values[i] >> (8 * b));
        s_send(UDS_EVT_GB_STATS, 0, payload, sizeof(payload));
        if (s_front == FRONT_PICO && s_pico_at == PICO_AT_PORT) {
            logf_host("clock (link port): %u exchanges to the wire, %u kept from it; %lu bytes in 5 s, %u times the other side was "
                      "clocking, %u times the clock line stuck low",
                      s_clock.exchanges, s_clock.quiet, (unsigned long)s_pico.round_trips, s_port.busy, s_port.stuck);
            s_pico.round_trips = 0;
            s_pico.round_trip_sum_us = 0;
            s_pico.round_trip_max_us = 0;
        } else if (s_front == FRONT_PICO) {
            logf_host("clock (Pico): %u exchanges to the wire, %u kept from it; %u bytes with no reply, %u replies with no byte out; "
                      "%lu bytes in 5 s, round trip %lu us on average, %lu at most",
                      s_clock.exchanges, s_clock.quiet, s_pico.timeouts, s_pico.stray_replies, (unsigned long)s_pico.round_trips,
                      (unsigned long)(s_pico.round_trips ? s_pico.round_trip_sum_us / s_pico.round_trips : 0),
                      (unsigned long)s_pico.round_trip_max_us);
            s_pico.round_trips = 0;
            s_pico.round_trip_sum_us = 0;
            s_pico.round_trip_max_us = 0;
        }
    }
}

/* Brings everything up to date: frames the radio received, then the timers of the join, the session and the slave. */
/* Frames are taken a few at a time, so that a transfer request never waits behind a long queue of them. Returns true when more are
 * waiting. Each pass is timed; a slow one is reported with what it did, and the worst figures go out every few seconds. */
static bool service(void)
{
    const int64_t start = esp_timer_get_time();
    s_now = now_ms();
    size_t length;
    uint8_t *item;
    unsigned frames = 0;
    bool more = false;
    while ((item = xRingbufferReceive(s_rx_ring, &length, 0)) != NULL) {
        const int64_t frame_start = esp_timer_get_time();
        air_rx(item, length);
        vRingbufferReturnItem(s_rx_ring, item);
        const uint32_t frame_us = (uint32_t)(esp_timer_get_time() - frame_start);
        if (frame_us > s_timing.max_frame_us) s_timing.max_frame_us = frame_us;
        ++s_timing.frames;
        if (++frames == RX_PER_PASS) {
            more = true;
            break;
        }
    }
    air_poll();
    joiner_poll();
    udsWirePoll(&s_wire, s_now);
    if (s_front == FRONT_PICO) {
        if (s_pico_at == PICO_AT_PORT) {
            port_poll();
        } else {
            pico_poll();
        }
    }
    report_state();
    const uint32_t pass_us = (uint32_t)(esp_timer_get_time() - start);
    if (pass_us > s_timing.max_pass_us) s_timing.max_pass_us = pass_us;
    if (pass_us > SLOW_PASS_US) {
        logf_host("slow pass: %lu ms (%u frames, room %d, session %d, wire phase %d)", (unsigned long)(pass_us / 1000), frames,
                  (int)s_room.state, s_session_active ? (int)s_session->state : -1, (int)s_wire.phase);
    }
    if (s_now - s_timing.last_report_ms >= STATS_MS) {
        s_timing.last_report_ms = s_now;
        logf_host("timing: worst pass %lu us, worst frame %lu us, frames %lu, frames dropped (queue full) %lu, stack free %u bytes",
                  (unsigned long)s_timing.max_pass_us, (unsigned long)s_timing.max_frame_us, (unsigned long)s_timing.frames,
                  (unsigned long)s_rx_dropped, (unsigned)uxTaskGetStackHighWaterMark(NULL));
        s_timing.max_pass_us = s_timing.max_frame_us = 0;
        if (!s_host && s_session_active) { /* GB-Link merge (diagnosis, to be removed): where the session and the wire are */
            const struct UDSSession *x = s_session;
            unsigned ahead = 0;
            for (unsigned i = 0; i < UDS_OUT_OF_ORDER; ++i) ahead += x->recvPending[i];
            logf_host("session: state %d; units sent to %ld, flushed to %ld, acked to %ld; received to %ld (%u waiting, %u past a gap, "
                      "%u in, %u repeats); frames %u in (%u rejected), %u out",
                      (int)x->state, (long)x->sendNext, (long)x->sendFlushed, (long)x->sendAcked, (long)x->recvNext, x->recvCount, ahead,
                      x->unitsReceived, x->duplicateUnits, x->framesReceived, x->framesRejected, x->framesSent);
            logf_host("wire: phase %d, units %u out %u in, debt %u, pending %d, rx %u; block %u storing %d (%u left, %u FE); "
                      "clock: %u exchanges, %u kept; air: %u sent, %u failed",
                      (int)s_wire.phase, s_wire.sentUnits, s_wire.recvUnits, s_wire.readDebt, s_wire.pending, s_wire.rxCount,
                      s_wire.blockIndex, (int)s_wire.blockStoring, s_wire.blockRemaining, s_wire.blockUnderruns, s_clock.exchanges,
                      s_clock.quiet, s_air.frames_sent, s_air.tx_failed);
            if (s_hosting.on) uds_host_note_counts();
        }
    }
    return more;
}

static void stop_wrapper(void)
{
    if (!s_active) return;
    if (s_front == FRONT_PICO && s_pico_at == PICO_AT_PORT) {
        linkport_release();
    } else if (s_front == FRONT_PICO && s_pico.running) {
        const uint8_t cancel[1] = {PICO_CMD_CANCEL};
        pico_send(PICO_CHANNEL_COMMAND, cancel, sizeof(cancel));
    }
    s_active = false;
    publish_status(false);
    hosting_stop(); /* GB-Link merge */
    radio_stop();
    s_cf.radio = false; /* GB-Link merge */
    memset(s_air.slot_key, 0, sizeof(s_air.slot_key));
    memset(s_air.data_key, 0, sizeof(s_air.data_key));
    s_session_active = false;
    /* Drop frames still queued from the radio. */
    size_t length;
    uint8_t *item;
    while ((item = xRingbufferReceive(s_rx_ring, &length, 0)) != NULL) vRingbufferReturnItem(s_rx_ring, item);
}

/* Starts the wrapper for `game` (kCartridge: the generation is detected). `host`: started by a host's GB_START, which gets the state
 * and stats. `pico`: this board clocks the cartridge, behind a Pico at the host or on its own link port (`at`). */
static int32_t begin_wrapper(const struct gb_game *game, bool host, bool trace, bool pico, enum pico_at at,
                             const uint16_t name[UDS_NAME_WORDS])
{
    s_game = game;
    memset(&s_air, 0, sizeof(s_air));
    if (!keys_load(UDS_KEY_SLOT_DATA, s_air.slot_key)) return ESP_ERR_NOT_FOUND;

    s_host = host;
    s_trace = trace;
    memcpy(s_name, name, sizeof(s_name));
    s_start_ms = (uint32_t)(esp_timer_get_time() / 1000);
    s_now = 0;
    srand(esp_random());
    /* A locally administered unicast address, as mGBA's joiner. */
    s_mac[0] = 0x02;
    s_mac[1] = 0x47;
    s_mac[2] = 0x42;
    for (int i = 3; i < 6; ++i) s_mac[i] = (uint8_t)esp_random();

    s_air.channel = kChannels[0];
    if (!s_cf.on) { /* GB-Link merge: a wrapper that waits for its cartridge starts the radio when the cartridge talks */
        esp_err_t err = radio_start(s_air.channel, s_mac, true);
        if (err != ESP_OK) {
            ESP_LOGE("gbwrap", "the wrapper cannot start: radio_start failed: %s", esp_err_to_name(err));
            memset(s_air.slot_key, 0, sizeof(s_air.slot_key));
            return err;
        }
    }
    s_air.last_hop_ms = 0;

    udsRoomInit(&s_room, s_mac, s_name, room_send, room_joined, room_pia, NULL);
    s_room.wantCommId = COMM_ID;
    s_room.wantCommMask = COMM_MASK;
    if (s_cf.on) s_room.accept = cart_first_accept; /* GB-Link merge */
    memset(s_session, 0, sizeof(*s_session));
    s_session_active = false;
    s_leave_start_ms = 0;
    s_leave_resent = false;
    udsWireInit(&s_wire, &(struct UDSUnitPort){
                             .context = NULL,
                             .ready = port_ready,
                             .queue = port_queue,
                             .flush = port_flush,
                             .pop = port_pop,
                             .peek = port_peek,
                             .waiting = port_waiting,
                             .trace = port_trace,
                         });
    udsWireSetGeneration(&s_wire, game == &kCartridge ? 0 : game->gen2 ? 2 : 1);
    udsWireSetCartEcho(&s_wire, true); /* a menu the cartridge chose first reaches the 3DS (uds-wire.h) */
    s_front = pico ? FRONT_PICO : FRONT_XFER;
    s_pico_at = pico ? (uint8_t)at : PICO_AT_HOST;
    memset(&s_pico, 0, sizeof(s_pico));
    memset(&s_port, 0, sizeof(s_port));
    s_port.power = 0xFF; /* the first reading is logged */
    udsClockInit(&s_clock, &s_wire, true, UDS_CLOCK_MAIL_HOLD_AHEAD);
    if (s_trace) udsClockSetTrace(&s_clock, clock_trace, NULL);
    s_exchanges = 0;
    memset(&s_timing, 0, sizeof(s_timing));
    s_rx_dropped = 0;
    memset(s_reported, 0xFF, sizeof(s_reported));
    s_last_stats_ms = 0;
    s_active = true;
    const char *where = s_front != FRONT_PICO          ? ""
                        : s_pico_at == PICO_AT_PORT ? ", on this board's link port: this board drives the clock"
                                                    : ", behind a Pico: this board drives the clock";
    if (game == &kCartridge) {
        logf_host("wrapper started for a cartridge whose generation its first sync will tell%s", where);
    } else {
        logf_host("wrapper started for %s (Gen %d)%s", game->title, game->gen2 ? 2 : 1, where);
    }
    return ESP_OK;
}

/* GB_START {flags:u8 (bit 0: send the wrapper's log, bit 1: Pico, bit 2: detect the generation, bit 3: the link port), title[16] (the
 * cartridge header's, 0x134), name[20] (UTF-16LE, 10 words)}. A wrapper the board started on its own gives way. */
static int32_t start_wrapper(const struct request *request)
{
    stop_wrapper();
    if (request->length < 1 + 16) return ESP_ERR_INVALID_SIZE;
    const uint8_t flags = request->data[0];
    const bool port = flags & UDS_GB_START_PORT;
    if (port && !linkport_enabled()) return ESP_ERR_INVALID_STATE; /* built without CONFIG_UDS_LINK_PORT */
    const bool pico = port || (flags & UDS_GB_START_PICO);
    const struct gb_game *game = NULL;
    if (pico && (flags & UDS_GB_START_DETECT)) {
        game = &kCartridge;
    } else {
        char title[TITLE_KEY + 1] = {0};
        for (int i = 0; i < TITLE_KEY; ++i) {
            uint8_t ch = request->data[1 + i];
            if (ch < 0x20 || ch >= 0x7F) break;
            title[i] = (char)ch;
        }
        for (size_t i = 0; i < sizeof(kGames) / sizeof(kGames[0]); ++i) {
            if (!strncmp(title, kGames[i].title, TITLE_KEY)) game = &kGames[i];
        }
    }
    if (!game) return ESP_ERR_NOT_SUPPORTED;
    uint16_t name[UDS_NAME_WORDS] = {'G', 'B'};
    if (request->length >= 1 + 16 + 20) {
        for (int i = 0; i < UDS_NAME_WORDS; ++i) name[i] = (uint16_t)(request->data[17 + 2 * i] | (request->data[18 + 2 * i] << 8));
    }
    s_host_claimed = true;
    memset(&s_cf, 0, sizeof(s_cf)); /* GB-Link merge: a host's wrapper starts as before */
    return begin_wrapper(game, true, flags & UDS_GB_START_LOG, pico, port ? PICO_AT_PORT : PICO_AT_HOST, name);
}

/* A Game Boy is on the link port, with no host: the wrapper runs on its own, for a cartridge whose generation its first sync will tell.
 * Nothing is logged or reported (nobody is listening); the screen shows where it is. */
static int32_t start_standalone(void)
{
    memset(&s_cf, 0, sizeof(s_cf)); /* GB-Link merge: it waits for the cartridge (cart_first_clock) */
    s_cf.on = true;
    return begin_wrapper(&kCartridge, false, false, true, PICO_AT_PORT, kStandaloneName);
}

/* With nothing running and the board free to start on its own: a link port with a Game Boy on it (or no sense pin to say otherwise)
 * starts the wrapper. */
static void probe_port(void)
{
    if (!linkport_enabled()) return;
    const enum linkport_power power = linkport_power(NULL);
    if (power == LINKPORT_POWER_GB || power == LINKPORT_POWER_UNKNOWN) start_standalone();
}

/* On its own, on the link port: a console gone for a while (switched off, unplugged, or a GBA game now) stops the wrapper, and the
 * radio with it; probe_port starts it again when a Game Boy is back. */
static void watch_standalone_port(void)
{
    if (s_active && !s_host && s_front == FRONT_PICO && s_pico_at == PICO_AT_PORT && s_port.power_lost_us &&
        esp_timer_get_time() - s_port.power_lost_us >= PORT_POWER_GONE_US) {
        stop_wrapper();
    }
    if (s_active && !s_host && s_cf.on && s_cf.left) stop_wrapper(); /* GB-Link merge: the cartridge left the Cable Club (s_cf) */
}

/* GB_XFER {master:u8}: the cartridge clocked a transfer out. The answer is the byte the slave shifts back in that same transfer. */
static void transfer(const struct request *request)
{
    uint8_t payload[2] = {UDS_WIRE_IDLE_LINE, 0xFF};
    if (s_active && s_front == FRONT_XFER && request->length >= 1) {
        service();
        payload[0] = udsWirePreload(&s_wire);
        udsWireExchanged(&s_wire, s_now, request->data[0]);
        payload[1] = (uint8_t)s_wire.phase;
        ++s_exchanges;
    }
    s_send(UDS_EVT_GB_REPLY, request->seq, payload, sizeof(payload));
}

static void handle(const struct request *request)
{
    switch (request->type) {
    case UDS_CMD_GB_START:
        send_status(request->type, request->seq, start_wrapper(request));
        break;
    case UDS_CMD_GB_XFER:
        transfer(request);
        break;
    case UDS_CMD_GB_PICO:
        pico_receive(request);
        break;
    case GBWRAP_REQ_HOST:
        /* A host has the board from now on: a wrapper running on its own stops, and none starts until the board restarts. */
        s_host_claimed = true;
        if (s_active && !s_host) stop_wrapper();
        break;
    case UDS_CMD_GB_STOP:
    case UDS_CMD_STOP:
        stop_wrapper();
        send_status(request->type, request->seq, ESP_OK);
        break;
    default:
        send_status(request->type, request->seq, ESP_ERR_NOT_SUPPORTED);
        break;
    }
}

static void gbwrap_task(void *arg)
{
    (void)arg;
    struct request request;
    bool more = false;
    for (;;) {
        /* With frames still waiting, look for a request and go straight on; otherwise wait a millisecond (or for the next start, and
         * while the board may start on its own, for the next look at the link port). */
        const bool may_start = !s_active && standalone_allowed();
        const TickType_t wait = s_active ? (more ? 0 : 1) : may_start ? pdMS_TO_TICKS(100) : portMAX_DELAY;
        bool got = xQueueReceive(s_queue, &request, wait) == pdTRUE;
        more = s_active && service();
        if (got) handle(&request);
        watch_standalone_port();
        if (may_start && !s_active) probe_port();
    }
}

void gbwrap_init(gbwrap_send_t send)
{
    s_send = send;
    s_session = calloc(1, sizeof(*s_session));
    s_buffers = calloc(1, sizeof(*s_buffers));
    configASSERT(s_session && s_buffers);
    s_queue = xQueueCreate(QUEUE_LENGTH, sizeof(struct request));
    s_rx_ring = xRingbufferCreate(RX_RING_BYTES, RINGBUF_TYPE_NOSPLIT);
    linkport_init(); /* does nothing without CONFIG_UDS_LINK_PORT */
    if (xTaskCreate(gbwrap_task, "gbwrap", TASK_STACK, NULL, TASK_PRIORITY, NULL) != pdPASS) {
        ESP_LOGE("gbwrap", "no memory for the wrapper's task (%u byte stack): GB_START will go unanswered", (unsigned)TASK_STACK);
    }
}

void gbwrap_host_hello(void)
{
    gbwrap_request(GBWRAP_REQ_HOST, 0, NULL, 0);
}

void gbwrap_request(uint8_t type, uint8_t seq, const uint8_t *payload, size_t length)
{
    struct request request = {.type = type, .seq = seq};
    if (length > sizeof(request.data)) length = sizeof(request.data);
    request.length = (uint8_t)length;
    if (length) memcpy(request.data, payload, length);
    xQueueSend(s_queue, &request, portMAX_DELAY);
}

bool gbwrap_active(void)
{
    return s_active;
}

void gbwrap_get_status(gbwrap_status_t *status)
{
    portENTER_CRITICAL(&s_status_lock);
    *status = s_status;
    portEXIT_CRITICAL(&s_status_lock);
}

bool gbwrap_sink_rx(const uint8_t *payload, size_t length)
{
    if (xRingbufferSend(s_rx_ring, payload, length, 0) == pdTRUE) return true;
    ++s_rx_dropped;
    return false;
}
