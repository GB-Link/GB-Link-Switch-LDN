/* The link port behind a GB-Link (gblink_port.h). */
#include "gblink_port.h"

#include "sdkconfig.h"

#if CONFIG_UDS_LINK_PORT

#include <string.h>

#include "driver/uart.h"
#include "soc/uart_reg.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* The Switch bridge's UART to the GB-Link (common/pico_link.c), which is not running in this mode. */
#define UART_PORT UART_NUM_1
#define BAUD 921600

/* The GB-Link's frames (GBLink-Firmware src/layers/serialLayer.cpp, control.hpp, sections/gbProtocol.hpp). */
#define SYNC0 0x47 /* 'G' */
#define SYNC1 0x42 /* 'B' */
#define HEADER 5
#define CHANNEL_COMMAND 0x00
#define CHANNEL_DATA 0x01
#define CHANNEL_STATUS 0x02
#define MAX_PAYLOAD 64
#define CMD_SET_MODE 0x00 /* {mode} */
#define MODE_GB_LINK 0x02
#define CMD_SET_TIMING 0x30 /* {us between transfers:u24 LE, bytes per transfer:u8} */
#define CMD_ACTIVE 0x33
#define CMD_PASSIVE 0x34
#define CMD_IDLE_BYTE 0x36 /* {byte}: answered while nothing is queued */
#define CMD_RESTART 0x38   /* passive starts over: the queues cleared, the idle byte next */
#define CMD_VOLTAGE_3V3 0x40
#define CMD_VOLTAGE_5V 0x41
#define STATUS_GB_MODE_ACTIVE 0xFF0A
#define STATUS_GB_SESSION_FINISHED 0xFF0C

/* Game Boy mode is asked for again this often until the GB-Link says it is in it (the two boards may power up apart). */
#define SETUP_RESEND_US 500000
/* A byte the GB-Link clocks comes back in some 0.3 ms. */
#define REPLY_TIMEOUT_US 20000

#define IDLE_LINE 0xFF /* nobody there */
#define NO_DATA 0xFE   /* the cartridge sends its byte again */
#define OFFER 0x01     /* a cartridge's offer, and the answer that makes it the slave */

#define DATA_BYTES 32 /* a power of two */
#define TAKEN_BYTES 8 /* a power of two */
#define QUEUED 8      /* a power of two */
#define EXCHANGES 64  /* a power of two */

enum sub { SUB_ACTIVE, SUB_PASSIVE };

/* A byte queued at the GB-Link in passive mode: an answer of linkport_answer's, or a player-1 session's reply. */
struct queued_byte {
    uint8_t byte;
    bool reply;
};

static struct {
    bool used, enabled;
    int tx, rx;
    bool gb_mode;      /* the GB-Link said it is in Game Boy mode */
    int64_t setup_us;  /* when Game Boy mode was last asked for */
    enum sub sub;      /* the GB-Link's, as last set */
    uint8_t idle;      /* the GB-Link's idle byte, as last set */
    int want;          /* what linkport_answer answers with, -1: nothing */
    bool hold;         /* the cartridge took 01: it is the slave and is clocked until linkport_release */
    volatile bool slave; /* a player-1 session (gblink_port_slave_start): the player-1 task alone reads the GB-Link */
    /* The bytes queued at the GB-Link in passive mode whose exchange it has not reported yet, oldest first. It reports the cartridge's
       byte of each exchange answered with one of them, in turn, and nothing of an exchange answered with its idle byte. */
    struct queued_byte queued[QUEUED];
    uint32_t queued_in, queued_out;
    uint8_t data[DATA_BYTES];
    uint32_t data_in, data_out;
    uint8_t taken[TAKEN_BYTES];
    uint32_t taken_in, taken_out;
    struct {
        uint8_t in, sent;
        bool reply;
    } exchanges[EXCHANGES];
    uint32_t exchanges_in, exchanges_out, exchanges_lost;
    uint8_t rx_state, rx_channel;
    uint16_t rx_length, rx_pos;
    uint8_t rx_buf[MAX_PAYLOAD];
} s = {.want = -1};

static void send(uint8_t channel, const uint8_t *payload, size_t length)
{
    uint8_t frame[HEADER + MAX_PAYLOAD];
    frame[0] = SYNC0;
    frame[1] = SYNC1;
    frame[2] = channel;
    frame[3] = (uint8_t)length;
    frame[4] = (uint8_t)(length >> 8);
    memcpy(frame + HEADER, payload, length);
    uart_write_bytes(UART_PORT, frame, HEADER + length);
}

static void command1(uint8_t id)
{
    send(CHANNEL_COMMAND, &id, 1);
}

static void command2(uint8_t id, uint8_t value)
{
    const uint8_t bytes[2] = {id, value};
    send(CHANNEL_COMMAND, bytes, sizeof(bytes));
}

static void queue(uint8_t byte, bool reply)
{
    send(CHANNEL_DATA, &byte, 1);
    s.queued[s.queued_in % QUEUED] = (struct queued_byte){.byte = byte, .reply = reply};
    ++s.queued_in;
}

static void set_idle(uint8_t byte)
{
    if (byte == s.idle) return;
    command2(CMD_IDLE_BYTE, byte);
    s.idle = byte;
}

/* Passive mode, its idle byte first; from active mode only: the GB-Link's program is not restarted while the cartridge may be in the
 * middle of a byte (the restart command does not wait for the end of one). */
static void enter_passive(uint8_t idle)
{
    if (s.sub == SUB_PASSIVE) {
        set_idle(idle);
        return;
    }
    command2(CMD_IDLE_BYTE, idle);
    s.idle = idle;
    command1(CMD_PASSIVE);
    s.sub = SUB_PASSIVE;
    s.queued_in = s.queued_out = 0; /* passive mode starts with nothing queued */
}

/* Answers kept queued at the GB-Link. The 01 that makes the cartridge the slave one at a time, and only it answers an offer: the wrapper
 * hears each one it makes the slave. Any other two, so that the GB-Link, which loads a byte for the next exchange when one is over,
 * always has one: an exchange answered with the idle byte is not reported, and the first exchanges of a player-1 session must be. */
static unsigned answers_kept(void)
{
    return s.want == OFFER ? 1 : 2;
}

static void keep_answers(void)
{
    while (s.queued_in - s.queued_out < answers_kept()) queue((uint8_t)s.want, false);
}

/* Puts the GB-Link in the mode the wrapper needs now: passive while the cartridge's offers are to be answered, active once the
 * cartridge is the slave or nothing is to be answered. The idle byte is the answer too (but for an offer), should the queue run dry. */
static void apply(void)
{
    if (!s.gb_mode || s.slave) return;
    s.data_in = s.data_out = 0;
    if (s.want >= 0 && !s.hold) {
        enter_passive(s.want == OFFER ? IDLE_LINE : (uint8_t)s.want);
        keep_answers();
    } else if (s.sub != SUB_ACTIVE) {
        command1(CMD_ACTIVE);
        s.sub = SUB_ACTIVE;
        s.queued_in = s.queued_out = 0;
    }
}

/* The cartridge clocked a byte the oldest queued one went out with. In a player-1 session it is an exchange of the session's; before
 * one it is taken, and a cartridge whose offer was answered 01 is the slave from now on. */
static void reported(uint8_t in)
{
    const struct queued_byte sent = s.queued[s.queued_out % QUEUED];
    ++s.queued_out;
    if (s.slave) {
        if (s.exchanges_in - s.exchanges_out < EXCHANGES) {
            s.exchanges[s.exchanges_in % EXCHANGES].in = in;
            s.exchanges[s.exchanges_in % EXCHANGES].sent = sent.byte;
            s.exchanges[s.exchanges_in % EXCHANGES].reply = sent.reply;
            ++s.exchanges_in;
        } else {
            ++s.exchanges_lost;
        }
        return;
    }
    /* (an answer from before a change of answer is not taken, as on this board's own link port) */
    if (s.want == sent.byte && s.taken_in - s.taken_out < TAKEN_BYTES) s.taken[s.taken_in++ % TAKEN_BYTES] = in;
    if (s.want == OFFER && sent.byte == OFFER && in == OFFER) {
        s.hold = true;
        apply();
    } else if (s.want >= 0 && !s.hold) {
        keep_answers();
    }
}

static void on_frame(uint8_t channel, const uint8_t *payload, size_t length)
{
    if (channel == CHANNEL_STATUS && length >= 2) {
        const uint16_t status = (uint16_t)(payload[0] | (payload[1] << 8));
        if (status == STATUS_GB_MODE_ACTIVE) {
            /* Game Boy mode starts active, with nothing queued; the GB-Link waits 1 ms after each byte unless told otherwise, and
               the gaps are the wrapper's own. */
            static const uint8_t timing[5] = {CMD_SET_TIMING, 0, 0, 0, 1};
            send(CHANNEL_COMMAND, timing, sizeof(timing));
            s.gb_mode = true;
            s.sub = SUB_ACTIVE;
            s.idle = 0;
            s.queued_in = s.queued_out = 0;
            if (s.slave) enter_passive(NO_DATA);
            apply();
        } else if (status == STATUS_GB_SESSION_FINISHED) {
            s.gb_mode = false;
            s.setup_us = 0;
        }
        return;
    }
    if (channel != CHANNEL_DATA) return;
    for (size_t i = 0; i < length; ++i) {
        if (s.sub == SUB_PASSIVE) {
            if (s.queued_in != s.queued_out) reported(payload[i]);
        } else if (s.data_in - s.data_out < DATA_BYTES) {
            s.data[s.data_in++ % DATA_BYTES] = payload[i];
        }
    }
}

static void feed(uint8_t b)
{
    switch (s.rx_state) {
    case 0:
        if (b == SYNC0) s.rx_state = 1;
        break;
    case 1:
        s.rx_state = b == SYNC1 ? 2 : b == SYNC0 ? 1 : 0;
        break;
    case 2:
        s.rx_channel = b;
        s.rx_state = 3;
        break;
    case 3:
        s.rx_length = b;
        s.rx_state = 4;
        break;
    case 4:
        s.rx_length |= (uint16_t)(b << 8);
        s.rx_pos = 0;
        if (s.rx_length > MAX_PAYLOAD) {
            s.rx_state = 0;
        } else if (!s.rx_length) {
            on_frame(s.rx_channel, s.rx_buf, 0);
            s.rx_state = 0;
        } else {
            s.rx_state = 5;
        }
        break;
    default:
        s.rx_buf[s.rx_pos++] = b;
        if (s.rx_pos >= s.rx_length) {
            on_frame(s.rx_channel, s.rx_buf, s.rx_length);
            s.rx_state = 0;
        }
        break;
    }
}

/* Takes what the GB-Link sent; with nothing there waits up to `wait` for its first byte. */
static void pump(TickType_t wait)
{
    uint8_t bytes[64];
    size_t buffered = 0;
    uart_get_buffered_data_len(UART_PORT, &buffered);
    int n = 0;
    if (buffered) {
        n = uart_read_bytes(UART_PORT, bytes, buffered < sizeof(bytes) ? buffered : sizeof(bytes), 0);
    } else if (wait) {
        n = uart_read_bytes(UART_PORT, bytes, 1, wait);
    }
    for (int i = 0; i < n; ++i) feed(bytes[i]);
}

static void service(void)
{
    if (!s.enabled || s.slave) return;
    pump(0);
    const int64_t now = esp_timer_get_time();
    if (s.gb_mode || (s.setup_us && now - s.setup_us < SETUP_RESEND_US)) return;
    s.setup_us = now ? now : 1;
    command1(CMD_VOLTAGE_5V);
    command2(CMD_SET_MODE, MODE_GB_LINK);
}

void gblink_port_use(int tx_gpio, int rx_gpio)
{
    s.used = true;
    s.tx = tx_gpio;
    s.rx = rx_gpio;
}

bool gblink_port_used(void)
{
    return s.used;
}

esp_err_t gblink_port_init(void)
{
    if (s.enabled) return ESP_OK;
    const uart_config_t config = {
        .baud_rate = BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(UART_PORT, 1024, 0, 0, NULL, 0);
    if (err == ESP_OK) err = uart_param_config(UART_PORT, &config);
    if (err == ESP_OK) err = uart_set_pin(UART_PORT, s.tx, s.rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err == ESP_OK) {
        /* A frame comes in once the line has been quiet for two characters, not when the FIFO is nearly full. */
        const uart_intr_config_t interrupts = {
            .intr_enable_mask = UART_RXFIFO_FULL_INT_ENA_M | UART_RXFIFO_TOUT_INT_ENA_M,
            .rxfifo_full_thresh = 32,
            .rx_timeout_thresh = 2,
        };
        err = uart_intr_config(UART_PORT, &interrupts);
    }
    if (err != ESP_OK) return err;
    s.enabled = true;
    service();
    return ESP_OK;
}

bool gblink_port_enabled(void)
{
    return s.enabled;
}

enum linkport_power gblink_port_power(uint32_t *millivolts)
{
    if (millivolts) *millivolts = 0;
    service();
    return LINKPORT_POWER_UNKNOWN;
}

uint8_t gblink_port_exchange(uint8_t out)
{
    service();
    if (!s.gb_mode || s.sub != SUB_ACTIVE) return IDLE_LINE;
    s.data_in = s.data_out = 0;
    send(CHANNEL_DATA, &out, 1);
    const int64_t until = esp_timer_get_time() + REPLY_TIMEOUT_US;
    do {
        pump(1);
        if (s.data_in != s.data_out) return s.data[s.data_out++ % DATA_BYTES];
    } while (s.gb_mode && s.sub == SUB_ACTIVE && esp_timer_get_time() < until);
    return IDLE_LINE;
}

void gblink_port_release(void)
{
    s.hold = false;
    s.want = -1;
    s.taken_in = s.taken_out = 0;
    service();
    apply();
}

void gblink_port_answer(int byte)
{
    service();
    if (byte >= 0) byte &= 0xFF;
    if (byte == s.want) return;
    s.want = byte;
    s.taken_in = s.taken_out = 0;
    apply();
}

bool gblink_port_answer_taken(uint8_t *in)
{
    service();
    if (s.taken_in == s.taken_out) return false;
    *in = s.taken[s.taken_out++ % TAKEN_BYTES];
    return true;
}

void gblink_port_slave_start(void)
{
    s.want = -1;
    s.taken_in = s.taken_out = 0;
    s.exchanges_in = s.exchanges_out = s.exchanges_lost = 0;
    if (s.gb_mode) enter_passive(NO_DATA);
    __sync_synchronize();
    s.slave = true;
}

void gblink_port_slave_stop(void)
{
    s.slave = false;
}

bool gblink_port_slave_wait(TickType_t wait)
{
    pump(wait);
    size_t buffered = 0;
    while (uart_get_buffered_data_len(UART_PORT, &buffered) == ESP_OK && buffered) pump(0);
    return s.exchanges_in != s.exchanges_out;
}

unsigned gblink_port_slave_ahead(void)
{
    return s.queued_in - s.queued_out;
}

void gblink_port_slave_queue(uint8_t byte)
{
    queue(byte, true);
}

bool gblink_port_slave_take(uint8_t *in, uint8_t *sent, bool *reply)
{
    if (s.exchanges_in == s.exchanges_out) return false;
    *in = s.exchanges[s.exchanges_out % EXCHANGES].in;
    *sent = s.exchanges[s.exchanges_out % EXCHANGES].sent;
    *reply = s.exchanges[s.exchanges_out % EXCHANGES].reply;
    ++s.exchanges_out;
    return true;
}

uint32_t gblink_port_slave_lost(void)
{
    return s.exchanges_lost;
}

void gblink_port_leave(void)
{
    if (!s.enabled) return;
    command2(CMD_IDLE_BYTE, IDLE_LINE);
    command1(s.sub == SUB_PASSIVE ? CMD_RESTART : CMD_PASSIVE);
    command1(CMD_VOLTAGE_3V3);
    uart_wait_tx_done(UART_PORT, pdMS_TO_TICKS(50));
}

#endif
