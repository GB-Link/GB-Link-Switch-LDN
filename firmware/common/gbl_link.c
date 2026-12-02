#include "gbl_link.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_mode.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ldn_control.h"
#include "ldn_wire.h"
#include "sdkconfig.h"
#include "transport.h"
#if CONFIG_UDS_LINK_PORT
#include "linkport.h"
#endif
#define printf ldn_wire_printf

#define SYNC0 0x47 /* 'G' */
#define SYNC1 0x42 /* 'B' */
#define CH_COMMAND 0
#define CH_DATA 1
#define CH_STATUS 2
#define MAX_PAYLOAD 64

/* The GB-Link's commands that this board answers (GBLink-Firmware control.hpp, gbProtocol.hpp). */
#define CMD_SET_MODE 0x00
#define CMD_CANCEL 0x01
#define CMD_FIRMWARE_INFO 0x0F
#define CMD_TIMING 0x30
#define CMD_GB_ACTIVE 0x33
#define CMD_GB_PASSIVE 0x34
#define CMD_GB_HYBRID 0x35
#define CMD_GB_IDLE_BYTE 0x36
#define CMD_GB_CLEAR 0x37
#define CMD_GB_RESTART 0x38
#define MODE_GB_LINK 0x02
#define STATUS_GB_MODE_ACTIVE 0xFF0A

typedef struct
{
    uint8_t channel;
    uint8_t length;
    uint8_t payload[MAX_PAYLOAD];
} frame_t;

/* Frames wait here between the console reader and the mode loop: a client sends its first
   bytes right after selecting the mode. */
#define QUEUE 16
static frame_t s_queue[QUEUE];
static unsigned s_head, s_count;

static enum { RX_IDLE, RX_SYNC1, RX_CHANNEL, RX_LEN_LO, RX_LEN_HI, RX_PAYLOAD } s_rx;
static frame_t s_partial;
static uint16_t s_length, s_seen;

static bool s_gb_requested;
/* Timing as the GB-Link's 0x30 sets it: one byte per transfer, 1 ms after each by default. */
static uint32_t s_us_between = 1000;
static uint8_t s_bytes_per_transfer = 1;

bool gbl_feed(uint8_t byte, bool line_start)
{
    switch (s_rx)
    {
    case RX_IDLE:
        if (!line_start || byte != SYNC0) return false;
        s_rx = RX_SYNC1;
        return true;
    case RX_SYNC1:
        s_rx = byte == SYNC1 ? RX_CHANNEL : RX_IDLE;
        return true;
    case RX_CHANNEL:
        s_partial.channel = byte;
        s_rx = byte <= CH_STATUS ? RX_LEN_LO : RX_IDLE;
        return true;
    case RX_LEN_LO:
        s_length = byte;
        s_rx = RX_LEN_HI;
        return true;
    case RX_LEN_HI:
        s_length |= (uint16_t)byte << 8;
        s_seen = 0;
        if (s_length > MAX_PAYLOAD) { s_rx = RX_IDLE; return true; }
        if (s_length) { s_rx = RX_PAYLOAD; return true; }
        s_rx = RX_IDLE;
        break;
    case RX_PAYLOAD:
        s_partial.payload[s_seen++] = byte;
        if (s_seen < s_length) return true;
        s_rx = RX_IDLE;
        break;
    }
    /* A whole frame. A full queue drops the oldest, as the GB-Link's own queues do. */
    s_partial.length = (uint8_t)s_length;
    if (s_count == QUEUE) { s_head = (s_head + 1) % QUEUE; --s_count; }
    s_queue[(s_head + s_count) % QUEUE] = s_partial;
    ++s_count;
    return true;
}

static bool take(frame_t *frame)
{
    if (!s_count) return false;
    *frame = s_queue[s_head];
    s_head = (s_head + 1) % QUEUE;
    --s_count;
    return true;
}

static void send_frame(uint8_t channel, const uint8_t *payload, size_t length)
{
    uint8_t frame[5 + MAX_PAYLOAD];
    frame[0] = SYNC0;
    frame[1] = SYNC1;
    frame[2] = channel;
    frame[3] = (uint8_t)length;
    frame[4] = 0;
    memcpy(frame + 5, payload, length);
    bridge_transport_write(frame, 5 + length);
}

/* The commands every mode answers. True when `frame` was one of them. */
static bool common_command(const frame_t *frame)
{
    if (frame->channel != CH_COMMAND || frame->length == 0) return false;
    const uint8_t *p = frame->payload;
    switch (p[0])
    {
    case CMD_FIRMWARE_INFO:
    {
        unsigned major = 0, minor = 0, patch = 0;
        sscanf(BRIDGE_VERSION, "%u.%u.%u", &major, &minor, &patch);
        const uint8_t info[5] = {CMD_FIRMWARE_INFO, (uint8_t)major, (uint8_t)minor, (uint8_t)patch, 0};
        send_frame(CH_DATA, info, sizeof(info));
        return true;
    }
    case CMD_TIMING:
        if (frame->length >= 5)
        {
            s_us_between = (uint32_t)p[1] | (uint32_t)p[2] << 8 | (uint32_t)p[3] << 16;
            s_bytes_per_transfer = p[4] ? p[4] : 1;
        }
        return true;
    case 0x40: /* voltage 3.3 V or 5 V: the board's level shifters follow the console */
    case 0x41:
    case 0x42: /* LED colour */
        return true;
    default:
        return false;
    }
}

void gbl_request_gb(void) { s_gb_requested = true; }

void gbl_service(void (*release)(void))
{
    frame_t frame;
    while (!s_gb_requested && s_count)
    {
        const frame_t *next = &s_queue[s_head];
        if (next->channel == CH_COMMAND && next->length >= 2 && next->payload[0] == CMD_SET_MODE &&
            next->payload[1] == MODE_GB_LINK)
        {
            s_gb_requested = true;   /* left queued: GB mode answers it */
            break;
        }
        take(&frame);
        common_command(&frame);
    }
    if (!s_gb_requested) return;
#if CONFIG_UDS_LINK_PORT
    release();
    gbl_mode_run();
#else
    (void)release;
    s_gb_requested = false;
    printf("LDN_ERROR MODE_UNAVAILABLE GB\n");
#endif
}

#if CONFIG_UDS_LINK_PORT

static void send_status(uint16_t code)
{
    const uint8_t payload[2] = {(uint8_t)code, (uint8_t)(code >> 8)};
    send_frame(CH_STATUS, payload, sizeof(payload));
}

static void wait_between(void)
{
    if (s_us_between >= 3000) vTaskDelay(pdMS_TO_TICKS(s_us_between / 1000) + 1);
    else if (s_us_between) esp_rom_delay_us(s_us_between);
}

/* One data frame: its bytes clocked into the Game Boy, `s_bytes_per_transfer` at a time with
   the gap after each, and the Game Boy's bytes back as one frame. */
static void clock_frame(const frame_t *frame)
{
    uint8_t reply[MAX_PAYLOAD];
    for (unsigned i = 0; i < frame->length;)
    {
        const unsigned end = i + s_bytes_per_transfer < frame->length ? i + s_bytes_per_transfer : frame->length;
        for (; i < end; ++i) reply[i] = linkport_exchange(frame->payload[i]);
        wait_between();
    }
    send_frame(CH_DATA, reply, frame->length);
}

static void gb_command(const frame_t *frame)
{
    if (common_command(frame)) return;
    const uint8_t *p = frame->payload;
    switch (p[0])
    {
    case CMD_SET_MODE:
        if (frame->length >= 2 && p[1] == MODE_GB_LINK) send_status(STATUS_GB_MODE_ACTIVE);
        return;
    case CMD_CANCEL:
    case CMD_GB_PASSIVE:   /* not yet: this board drives the clock (active) in every case */
    case CMD_GB_HYBRID:
    case CMD_GB_ACTIVE:
    case CMD_GB_IDLE_BYTE:
    case CMD_GB_CLEAR:
    case CMD_GB_RESTART:
    default:
        return;
    }
}

static void report_pin1(void)
{
    uint32_t mv = 0;
    switch (linkport_power(&mv))
    {
    case LINKPORT_POWER_OFF: printf("LDN_GBA_VCC %u off\n", (unsigned)mv); break;
    case LINKPORT_POWER_GBA: printf("LDN_GBA_VCC %u gba\n", (unsigned)mv); break;
    case LINKPORT_POWER_GB: printf("LDN_GBA_VCC %u gb\n", (unsigned)mv); break;
    default: printf("LDN_GBA_VCC unwired\n"); break;
    }
}

static void text_command(const char *line)
{
    if (!*line) return;
    if (!strcmp(line, "LDN_BINARY") || !strcmp(line, "LDN_HELLO")) { ldn_wire_enable(); return; }
    if (!strncmp(line, "LDN_BEGIN ", 10))
    {
        char *end;
        const unsigned long id = strtoul(line + 10, &end, 16);
        if (*end || !id || strlen(line + 10) != 8) { printf("LDN_ERROR INVALID_SESSION\n"); return; }
        ldn_wire_session((uint32_t)id);
        printf("LDN_BEGUN\n");
        return;
    }
    if (!strcmp(line, "LDN_INFO"))
    {
        printf("LDN_INFO frlg-ldn-bridge %s chip=%s transport=%s\n", BRIDGE_VERSION, CONFIG_IDF_TARGET,
               bridge_transport_name());
        printf("LDN_BOOT reset=%s\n", ldn_control_reset_name());
        printf("LDN_MODE GB\n");
        report_pin1();
        return;
    }
    if (!strcmp(line, "LDN_MODE")) { printf("LDN_MODE GB\n"); return; }
    if (!strncmp(line, "LDN_MODE ", 9))
    {
        board_mode_t mode;
        if (!board_mode_parse(line + 9, &mode)) { printf("LDN_ERROR UNKNOWN_MODE\n"); return; }
        if (mode == BOARD_MODE_GB) { printf("LDN_MODE GB\n"); return; }
        if (mode == BOARD_MODE_WA) { printf("LDN_ERROR MODE_UNAVAILABLE WA\n"); return; }
        board_mode_restart_into(mode);
    }
    if (ldn_control_key_command(line)) return;
    printf("LDN_ERROR UNKNOWN_COMMAND\n");
}

static void poll_console(void)
{
    static char line[256];
    static size_t used;
    static bool overflow;
    static uint8_t bytes[256];
    const int n = bridge_transport_read(bytes, sizeof(bytes));
    for (int i = 0; i < n; ++i)
    {
        if (gbl_feed(bytes[i], ldn_wire_active() ? ldn_wire_between_frames() : used == 0)) continue;
        if (ldn_wire_active()) { ldn_wire_feed(bytes[i], text_command); continue; }
        if (bytes[i] == '\r') continue;
        if (bytes[i] == '\n')
        {
            line[used] = 0;
            if (!overflow) text_command(line);
            else printf("LDN_ERROR LINE_TOO_LONG\n");
            used = 0;
            overflow = false;
        }
        else if (used < sizeof(line) - 1) line[used++] = (char)bytes[i];
        else overflow = true;
    }
}

/* Text on the console only answers text: a GB-Link client reads every byte for frames, and a
   line holding "GB" would look like the start of one. */
void gbl_mode_run(void)
{
    board_mode_set_current(BOARD_MODE_GB);
    esp_log_level_set("*", ESP_LOG_NONE);
    for (;;)
    {
        poll_console();
        frame_t frame;
        bool any = false;
        while (take(&frame))
        {
            any = true;
            if (frame.channel == CH_DATA) clock_frame(&frame);
            else if (frame.channel == CH_COMMAND && frame.length) gb_command(&frame);
        }
        if (!any) vTaskDelay(1);
    }
}

void gbl_mode_boot(void)
{
    bridge_transport_init();
    linkport_init();
    gbl_mode_run();
}

#else

void gbl_mode_run(void) { abort(); }
void gbl_mode_boot(void) { abort(); }

#endif
