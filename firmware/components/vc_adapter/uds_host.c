/* The host's side of a UDS network (uds_host.h). Ported from PokeUDS (Gr3nSkyDragon, AGPL-3.0): pokeuds/uds/station.py, beacon.py
 * and data.py. The frame and key formats are the joiner's (gbwrap/uds-ccmp.c, gbwrap/uds-room.c) seen from the other side. */
#include "uds_host.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_random.h"
#include "esp_timer.h" /* diagnostic (to be removed) */
#include "latency.h"   /* ... */
#include "psa/crypto.h"

#include <mgba-util/md5.h>
#include <mgba/internal/gb/sio/uds-ccmp.h>
#include <mgba/internal/gb/sio/uds-room.h>

#define MAX_NODES 2           /* the host and one joiner, as a retail Virtual Console host */
#define NODE_SLOT 0x1E        /* a node in the beacon's list */
#define EAPOL_SLOTS 16        /* the Logoff's node list always has sixteen */
#define EAPOL_NODE 0x28       /* a node there */
#define HOST_NODE 1
#define JOINER_NODE 2
#define BROADCAST_NODE 0xFFFF
#define MANAGEMENT_CHANNEL 3
#define CAPABILITIES 0x0431   /* every retail UDS frame */
#define BEACON_INTERVAL_TU 100
#define NETWORK_ID_BYTE 1     /* a retail host's network: id 1, attributes 0x8000; with 0 and 0 no console joined */
#define ATTRIBUTES 0x8000
#define HOST_STATUS 0x06      /* in the Logoff, as every retail host sends it */
#define CONNECTION_CLIENT 1
#define ETHERTYPE_SECURE 0x876D
#define ETHERTYPE_EAPOL 0x888E
#define EAPOL_START 0x0201
#define EAPOL_LOGOFF 0x0202
#define RECENT_PACKET_NUMBERS 32
#define FRAME_MAX 1600

/* The NWM beacon data key, from the NWM module (public; in Citra since 2017). */
static const uint8_t kBeaconKey[16] = {0x26, 0xE4, 0x42, 0x3F, 0x4B, 0x3F, 0x69, 0xF2, 0xEE, 0x94, 0x19, 0x5B, 0x49, 0xFF, 0x69, 0x59};
static const uint8_t kNintendoOui[3] = {0x00, 0x1F, 0x32};
static const uint8_t kBroadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

struct node {
    uint64_t seed; /* friend code seed */
    uint16_t name[10];
    uint16_t id;   /* 0: an empty slot */
};

static struct {
    bool running;
    struct uds_host_hooks hooks;
    uint8_t mac[6];
    uint8_t channel;
    uint32_t comm_id;
    uint32_t network_id;
    uint8_t update_counter;
    uint8_t total_nodes;
    uint8_t app_data[UDS_HOST_APP_DATA];
    uint8_t key[16];
    struct node nodes[MAX_NODES];
    uint64_t packet_number;
    uint16_t sequence;        /* 802.11 */
    uint16_t secure_sequence; /* SecureData */
    /* The joiner: authenticated, then joined once it has its node id. */
    bool peer;
    bool peer_joined;
    uint8_t peer_mac[6];
    uint64_t recent[RECENT_PACKET_NUMBERS]; /* its packet numbers: a retransmission repeats one */
    unsigned recent_count, recent_next;
} s_host;

/* From the heap on the first start, as the wrapper's own buffers (gbwrap.c), so that a board on the Switch side does not carry them. */
static struct {
    uint8_t frame[FRAME_MAX];   /* a frame for the air */
    uint8_t plain[FRAME_MAX];   /* a received frame, decrypted */
    uint8_t payload[FRAME_MAX]; /* a frame's plaintext before encryption */
} *s_buffers;
#define s_frame (s_buffers->frame)
#define s_plain (s_buffers->plain)
#define s_payload (s_buffers->payload)

/* Diagnosis (to be removed): what the joiner sent and what went out. */
static struct {
    unsigned frames, data, retries, repeats, undecrypted, pia, keepalives, sent;
} s_counts;

static void note(const char *format, ...)
{
    if (!s_host.hooks.note) return;
    char line[160];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    s_host.hooks.note(line);
}

static void put16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put16be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32be(uint8_t *p, uint32_t v)
{
    put16be(p, (uint16_t)(v >> 16));
    put16be(p + 2, (uint16_t)v);
}

static void put32le(uint8_t *p, uint32_t v)
{
    put16le(p, (uint16_t)v);
    put16le(p + 2, (uint16_t)(v >> 16));
}

static void put64be(uint8_t *p, uint64_t v)
{
    put32be(p, (uint32_t)(v >> 32));
    put32be(p + 4, (uint32_t)v);
}

static uint16_t get16be(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint64_t get64be(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}

static size_t put_ie(uint8_t *p, uint8_t tag, const uint8_t *value, size_t length)
{
    p[0] = tag;
    p[1] = (uint8_t)length;
    memcpy(p + 2, value, length);
    return 2 + length;
}

/* A node in the beacon's list (0x1E bytes) or in the Logoff's (0x28: four zero bytes before the id, six after). Big endian. */
static void pack_node(uint8_t *p, const struct node *node, bool eapol)
{
    put64be(p, node->seed);
    for (int i = 0; i < 10; ++i) put16be(p + 8 + 2 * i, node->name[i]);
    if (eapol) {
        memset(p + 28, 0, 4);
        put16be(p + 32, node->id);
        memset(p + 34, 0, 6);
    } else {
        put16be(p + 28, node->id);
    }
}

/* The node list's cipher: AES-CTR with the NWM beacon key under the counter host MAC, comm id (LE), id, a zero byte, network id
 * (LE), incremented as one 128-bit big-endian number. */
static void beacon_crypt(uint8_t *data, size_t length)
{
    uint8_t counter[16], stream[16];
    memcpy(counter, s_host.mac, 6);
    put32le(counter + 6, s_host.comm_id);
    counter[10] = NETWORK_ID_BYTE;
    counter[11] = 0;
    put32le(counter + 12, s_host.network_id);
    struct UDSAes aes;
    udsAesInit(&aes, kBeaconKey);
    for (size_t offset = 0; offset < length; offset += 16) {
        udsAesEncrypt(&aes, counter, stream);
        for (size_t i = 0; i < 16 && offset + i < length; ++i) data[offset + i] ^= stream[i];
        for (int i = 15; i >= 0 && ++counter[i] == 0; --i) {
        }
    }
}

static bool sha1(const uint8_t *data, size_t length, uint8_t out[20])
{
    size_t written = 0;
    return psa_hash_compute(PSA_ALG_SHA_1, data, length, out, 20, &written) == PSA_SUCCESS && written == 20;
}

/* The beacon, as a retail 3DS XL host sends it: the fixed fields, SSID (eight zero bytes), rates, DS, TIM, country, ERP, then three
 * Nintendo elements: a dummy, the network info with a SHA-1 over it and the application data, and the encrypted node list. The radio
 * fills in the timestamp and the sequence number of each copy. */
static void update_beacon(void)
{
    static const uint8_t kRates[7] = {0x96, 0x98, 0xA4, 0xB0, 0xC8, 0xE0, 0xEC};
    static const uint8_t kTim[4] = {0x00, 0x01, 0x01, 0x00};
    static const uint8_t kCountry[6] = {'J', 'P', 0x00, 0x01, 0x0D, 0x14};
    static const uint8_t kErp[1] = {0x00};
    static const uint8_t kDummy[7] = {0x00, 0x1F, 0x32, 20, 0x0A, 0x00, 0x00};
    uint8_t *f = s_frame;
    memset(f, 0, 24);
    put16le(f, 0x0080);
    memcpy(f + 4, kBroadcast, 6);
    memcpy(f + 10, s_host.mac, 6);
    memcpy(f + 16, s_host.mac, 6);
    size_t n = 24;
    memset(f + n, 0, 8); /* timestamp */
    n += 8;
    put16le(f + n, BEACON_INTERVAL_TU);
    put16le(f + n + 2, CAPABILITIES);
    n += 4;
    const uint8_t ssid[8] = {0};
    n += put_ie(f + n, 0, ssid, sizeof(ssid));
    n += put_ie(f + n, 1, kRates, sizeof(kRates));
    n += put_ie(f + n, 3, &s_host.channel, 1);
    n += put_ie(f + n, 5, kTim, sizeof(kTim));
    n += put_ie(f + n, 7, kCountry, sizeof(kCountry));
    n += put_ie(f + n, 42, kErp, sizeof(kErp));
    n += put_ie(f + n, 221, kDummy, sizeof(kDummy));

    /* Network info: OUI, type 21, comm id, id, update counter, attributes, network id, nodes, max nodes, padding (0x1F bytes);
     * the SHA-1 (computed with these 20 bytes zero); the application data's size and the data. */
    uint8_t info[0x1F + 20 + 1 + UDS_HOST_APP_DATA];
    memset(info, 0, sizeof(info));
    memcpy(info, kNintendoOui, 3);
    info[3] = 21;
    put32be(info + 4, s_host.comm_id);
    info[8] = NETWORK_ID_BYTE;
    info[9] = s_host.update_counter;
    put16be(info + 10, ATTRIBUTES);
    put32be(info + 12, s_host.network_id);
    info[16] = s_host.total_nodes;
    info[17] = MAX_NODES;
    info[0x1F + 20] = UDS_HOST_APP_DATA;
    memcpy(info + 0x1F + 21, s_host.app_data, UDS_HOST_APP_DATA);
    uint8_t digest[20];
    if (!sha1(info, sizeof(info), digest)) {
        note("host: no SHA-1 for the beacon");
        return;
    }
    memcpy(info + 0x1F, digest, 20);
    n += put_ie(f + n, 221, info, sizeof(info));

    /* The node list: MD5, then a zero bitmask and every slot, all encrypted. */
    uint8_t list[4 + 16 + 2 + MAX_NODES * NODE_SLOT];
    uint8_t *data = list + 4;
    uint8_t *plain = data + 16;
    memset(plain, 0, 2 + MAX_NODES * NODE_SLOT);
    for (int i = 0; i < MAX_NODES; ++i) pack_node(plain + 2 + i * NODE_SLOT, &s_host.nodes[i], false);
    md5Buffer(plain, 2 + MAX_NODES * NODE_SLOT, data);
    beacon_crypt(data, 16 + 2 + MAX_NODES * NODE_SLOT);
    memcpy(list, kNintendoOui, 3);
    list[3] = 24;
    n += put_ie(f + n, 221, list, sizeof(list));

    if (s_host.hooks.set_beacon) s_host.hooks.set_beacon(f, n);
}

static void send_management(uint16_t frame_control, const uint8_t *destination, const uint8_t *body, size_t length)
{
    const size_t size = udsBuildMgmtFrame(s_frame, sizeof(s_frame), frame_control, s_host.mac, destination, s_host.mac,
                                          s_host.sequence++, body, length);
    if (size && s_host.hooks.transmit) {
        s_host.hooks.transmit(s_frame, size);
        ++s_counts.sent;
    }
}

/* A CCMP data frame: to one station from the host (FromDS), or to everyone (no DS bits). */
static void send_data(const uint8_t *destination, const uint8_t *plain, size_t length)
{
    const bool group = destination[0] & 1;
    const int64_t seal_us = esp_timer_get_time(); /* diagnostic (to be removed) */
    const size_t size = udsBuildDataFrame(s_frame, sizeof(s_frame), s_host.key, plain, length, s_host.mac, destination, s_host.mac,
                                          group ? UDS_DS_NONE : UDS_DS_FROM, s_host.packet_number++, s_host.sequence++);
    lat_add(LAT_ENCRYPT, (uint32_t)(esp_timer_get_time() - seal_us));
    if (size && s_host.hooks.transmit) {
        s_host.hooks.transmit(s_frame, size);
        ++s_counts.sent;
    }
}

static void send_auth(const uint8_t *destination)
{
    const uint8_t body[6] = {0, 0, 2, 0, 0, 0}; /* open system, sequence 2, success */
    send_management(UDS_FC_AUTH, destination, body, sizeof(body));
}

/* Status 0, association id 1, the network id as eight hex digits for the SSID, the rates. */
static void send_assoc_response(const uint8_t *destination)
{
    static const uint8_t kRates[8] = {0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24};
    static const uint8_t kExtendedRates[4] = {0x30, 0x48, 0x60, 0x6C};
    uint8_t body[6 + 10 + 10 + 6];
    put16le(body, CAPABILITIES);
    put16le(body + 2, 0);
    put16le(body + 4, 1 | 0xC000);
    char ssid[9];
    snprintf(ssid, sizeof(ssid), "%08lX", (unsigned long)s_host.network_id);
    size_t n = 6;
    n += put_ie(body + n, 0, (const uint8_t *)ssid, 8);
    n += put_ie(body + n, 1, kRates, sizeof(kRates));
    n += put_ie(body + n, 50, kExtendedRates, sizeof(kExtendedRates));
    send_management(UDS_FC_ASSOC_RESPONSE, destination, body, n);
}

/* The LLC/SNAP header of every UDS data payload. */
static size_t put_llc(uint8_t *p, uint16_t ethertype)
{
    p[0] = 0xAA;
    p[1] = 0xAA;
    p[2] = 0x03;
    p[3] = p[4] = p[5] = 0;
    put16be(p + 6, ethertype);
    return 8;
}

/* The EAPoL-Logoff that gives the joiner its node id and the node list. */
static void send_logoff(void)
{
    uint8_t *p = s_payload;
    size_t n = put_llc(p, ETHERTYPE_EAPOL);
    put16be(p + n, EAPOL_LOGOFF);
    put16be(p + n + 2, 0);
    put16be(p + n + 4, JOINER_NODE);
    memcpy(p + n + 6, s_host.peer_mac, 6);
    const uint8_t status[6] = {0, 0, HOST_STATUS, 0, 0, 0};
    memcpy(p + n + 12, status, 6);
    p[n + 18] = s_host.total_nodes;
    p[n + 19] = MAX_NODES;
    memset(p + n + 20, 0, 4);
    n += 24;
    for (int i = 0; i < EAPOL_SLOTS; ++i, n += EAPOL_NODE) {
        if (i < MAX_NODES) {
            pack_node(p + n, &s_host.nodes[i], true);
        } else {
            memset(p + n, 0, EAPOL_NODE);
        }
    }
    send_data(s_host.peer_mac, p, n);
}

/* The joiner's EAPoL-Start: its node info. The beacon lists it before the Logoff goes: a retail console reads the next beacon right
 * after its Logoff and leaves again if that still shows the host alone. */
static void eapol_start(const uint8_t *body, size_t length)
{
    if (length < 0x30) return;
    if (s_host.peer_joined) { /* our Logoff was lost: the same answer again */
        send_logoff();
        return;
    }
    const uint16_t connection = get16be(body + 4);
    if (connection != CONNECTION_CLIENT) {
        note("host: a join of connection type %u (only players are taken)", connection);
        return;
    }
    struct node *node = &s_host.nodes[JOINER_NODE - 1];
    node->seed = get64be(body + 8);
    for (int i = 0; i < 10; ++i) node->name[i] = get16be(body + 16 + 2 * i);
    node->id = JOINER_NODE;
    s_host.total_nodes = 2;
    ++s_host.update_counter;
    update_beacon();
    s_host.peer_joined = true;
    send_logoff();
    char name[11];
    for (int i = 0; i < 10; ++i) name[i] = node->name[i] >= 0x20 && node->name[i] < 0x7F ? (char)node->name[i] : (node->name[i] ? '?' : 0);
    name[10] = 0;
    note("host: %s joined as node %u (%02x:%02x:%02x:%02x:%02x:%02x)", name, JOINER_NODE, s_host.peer_mac[0], s_host.peer_mac[1],
         s_host.peer_mac[2], s_host.peer_mac[3], s_host.peer_mac[4], s_host.peer_mac[5]);
    if (s_host.hooks.joined) s_host.hooks.joined();
}

/* The joiner's SecureData: its keep-alive (a management packet on channel 3 with 00, mirrored back) and its Pia frames. */
static void secure_data(const uint8_t *plain, size_t length)
{
    if (length < 12) return;
    const size_t end = 8 + get16be(plain + 8) < length ? 8 + get16be(plain + 8) : length;
    const unsigned count = get16be(plain + 10);
    size_t offset = 12;
    for (unsigned i = 0; i < count && offset + 10 <= end; ++i) {
        const size_t size = get16be(plain + offset);
        if (size < 10 || offset + size > end) break;
        const bool management = plain[offset + 2];
        const uint8_t channel = plain[offset + 3];
        const uint16_t destination = get16be(plain + offset + 6);
        const uint16_t source = get16be(plain + offset + 8);
        const uint8_t *payload = plain + offset + 10;
        const size_t payload_length = size - 10;
        offset += size;
        if (source == HOST_NODE || (destination != HOST_NODE && destination != BROADCAST_NODE)) continue;
        if (management) {
            if (channel == MANAGEMENT_CHANNEL && payload_length == 1 && payload[0] == 0) {
                ++s_counts.keepalives;
                const size_t n = udsBuildSecureData(s_payload, sizeof(s_payload), payload, 1, MANAGEMENT_CHANNEL, source, HOST_NODE,
                                                    s_host.secure_sequence++, true);
                if (n) send_data(s_host.peer_mac, s_payload, n);
            }
            continue;
        }
        if (channel == UDS_PIA_CHANNEL && s_host.hooks.pia) {
            ++s_counts.pia;
            s_host.hooks.pia(payload, payload_length);
        }
    }
}

static bool seen_packet_number(uint64_t number)
{
    for (unsigned i = 0; i < s_host.recent_count; ++i) {
        if (s_host.recent[i] == number) return true;
    }
    s_host.recent[s_host.recent_next] = number;
    s_host.recent_next = (s_host.recent_next + 1) % RECENT_PACKET_NUMBERS;
    if (s_host.recent_count < RECENT_PACKET_NUMBERS) ++s_host.recent_count;
    return false;
}

static void forget_peer(void)
{
    if (s_host.peer_joined) {
        memset(&s_host.nodes[JOINER_NODE - 1], 0, sizeof(struct node));
        s_host.total_nodes = 1;
        ++s_host.update_counter;
        update_beacon();
    }
    s_host.peer = false;
    s_host.peer_joined = false;
    s_host.recent_count = s_host.recent_next = 0;
}

void uds_host_receive(const uint8_t *frame, size_t size)
{
    if (!s_host.running || size < UDS_80211_HEADER) return;
    const uint16_t frame_control = (uint16_t)(frame[0] | (frame[1] << 8));
    const unsigned type = (frame_control >> 2) & 3, subtype = (frame_control >> 4) & 0xF;
    if (type == 1) return;
    const uint8_t *a1 = frame + 4, *a2 = frame + 10, *a3 = frame + 16;
    const uint8_t *transmitter = a2, *destination = a1, *bssid = a3;
    const bool to_ds = frame_control & 0x0100, from_ds = frame_control & 0x0200;
    if (type == 2 && to_ds && !from_ds) {
        destination = a3;
        bssid = a1;
    } else if (type == 2 && from_ds && !to_ds) {
        bssid = a2;
    }
    if (!memcmp(transmitter, s_host.mac, 6) || memcmp(bssid, s_host.mac, 6)) return;
    if (memcmp(destination, s_host.mac, 6) && memcmp(destination, kBroadcast, 6)) return;
    ++s_counts.frames;
    const uint8_t *body = frame + UDS_80211_HEADER;
    const size_t body_length = size - UDS_80211_HEADER;
    const bool from_peer = s_host.peer && !memcmp(transmitter, s_host.peer_mac, 6);

    if (type == 0) {
        /* Authentication and association are answered every time they come, retransmissions included: the radio does not
         * acknowledge them (it has a twin of our address), so the console resends until one of our answers reaches it. */
        if (subtype == 0xB && body_length >= 6 && body[2] == 1 && body[3] == 0) {
            if (s_host.peer_joined) return; /* full, or the joiner itself while joined */
            if (!from_peer) {
                s_host.peer = true;
                memcpy(s_host.peer_mac, transmitter, 6);
                s_host.recent_count = s_host.recent_next = 0;
            }
            send_auth(transmitter);
            send_assoc_response(transmitter); /* as azahar_uds does at once, which retail consoles take */
        } else if (subtype == 0 && from_peer && !s_host.peer_joined) {
            send_assoc_response(transmitter);
        } else if (subtype == 0xC && from_peer) {
            const bool joined = s_host.peer_joined;
            note("host: the 3DS left (deauthentication, reason %u)", body_length >= 2 ? body[0] | (body[1] << 8) : 0);
            forget_peer();
            if (joined && s_host.hooks.left) s_host.hooks.left();
        }
        return;
    }
    if (type != 2 || !(frame_control & 0x4000) || !from_peer || size > sizeof(s_plain) + UDS_DATA_OVERHEAD) return;
    ++s_counts.data;
    if (frame_control & 0x0800) ++s_counts.retries;
    size_t length = 0;
    struct UDSDataFrameInfo info;
    const int64_t open_us = esp_timer_get_time(); /* diagnostic (to be removed) */
    const bool opened = udsOpenDataFrame(s_host.key, frame, size, s_plain, &length, &info);
    lat_add(LAT_DECRYPT, (uint32_t)(esp_timer_get_time() - open_us));
    if (!opened) {
        ++s_counts.undecrypted;
        return;
    }
    if (seen_packet_number(info.packetNumber)) { /* a retransmission */
        ++s_counts.repeats;
        return;
    }
    if (length < 10 || s_plain[0] != 0xAA || s_plain[1] != 0xAA || s_plain[2] != 0x03) return;
    const uint16_t ethertype = get16be(s_plain + 6);
    if (ethertype == ETHERTYPE_EAPOL && get16be(s_plain + 8) == EAPOL_START) {
        eapol_start(s_plain + 8, length - 8);
    } else if (ethertype == ETHERTYPE_SECURE && s_host.peer_joined) {
        secure_data(s_plain, length);
    }
}

bool uds_host_send_pia(const uint8_t *frame, size_t size, bool everyone)
{
    if (!s_host.running || !s_host.peer_joined) return false;
    const size_t n = udsBuildSecureData(s_payload, sizeof(s_payload), frame, size, UDS_PIA_CHANNEL, everyone ? BROADCAST_NODE : JOINER_NODE,
                                        HOST_NODE, s_host.secure_sequence++, false);
    if (!n) return false;
    send_data(kBroadcast, s_payload, n);
    return true;
}

void uds_host_drop(void)
{
    if (s_host.running) forget_peer();
}

void uds_host_note_counts(void)
{
    note("host: from the 3DS %u frames, %u data (%u marked retry, %u repeats, %u not decrypted), %u Pia, %u keep-alives; %u sent",
         s_counts.frames, s_counts.data, s_counts.retries, s_counts.repeats, s_counts.undecrypted, s_counts.pia,
         s_counts.keepalives, s_counts.sent);
}

const uint8_t *uds_host_app_data(void)
{
    return s_host.app_data;
}

const uint8_t *uds_host_joiner_mac(void)
{
    return s_host.peer_mac;
}

bool uds_host_running(void)
{
    return s_host.running;
}

void uds_host_start(const struct uds_host_network *network, const struct uds_host_hooks *hooks)
{
    uds_host_stop();
    if (!s_buffers) s_buffers = calloc(1, sizeof(*s_buffers));
    if (!s_buffers) {
        if (hooks->note) hooks->note("host: no memory for the network's buffers");
        return;
    }
    psa_crypto_init();
    memset(&s_host, 0, sizeof(s_host));
    memset(&s_counts, 0, sizeof(s_counts));
    s_host.hooks = *hooks;
    memcpy(s_host.mac, network->mac, 6);
    s_host.channel = network->channel;
    s_host.comm_id = network->comm_id;
    do {
        s_host.network_id = esp_random();
    } while (!s_host.network_id);
    s_host.update_counter = 1;
    s_host.total_nodes = 1;
    /* Shaped as a retail host's: eight per-session bytes, 01, seven zeros. */
    esp_fill_random(s_host.app_data, 8);
    s_host.app_data[8] = 0x01;
    struct node *host = &s_host.nodes[HOST_NODE - 1];
    host->seed = (((uint64_t)esp_random() << 32) | esp_random()) & 0x00FFFFFFFFFFFFFFull;
    memcpy(host->name, network->name, sizeof(host->name));
    host->id = HOST_NODE;
    udsCcmpDeriveKey(network->slot_key, network->passphrase, network->passphrase_length, s_host.comm_id, s_host.network_id, s_host.mac,
                     NETWORK_ID_BYTE, s_host.key);
    s_host.packet_number = 1;
    s_host.running = true;
    update_beacon();
    note("host: network %08lx open on channel %u, comm id %08lx", (unsigned long)s_host.network_id, s_host.channel,
         (unsigned long)s_host.comm_id);
}

void uds_host_stop(void)
{
    if (!s_host.running) return;
    if (s_host.hooks.set_beacon) s_host.hooks.set_beacon(NULL, 0);
    memset(&s_host, 0, sizeof(s_host));
}
