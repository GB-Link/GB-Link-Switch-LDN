/* Copyright 2026 Gr3nSkyDragon. Licensed under GPLv3 or any later version.
 *
 * A Game Boy link port on this board's GPIOs (see linkport.h).
 */
#include "linkport.h"

#include "gblink_port.h" /* GB-Link merge */
#include "sdkconfig.h"

#if CONFIG_UDS_LINK_PORT

#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "soc/soc_caps.h" /* GB-Link merge */
#if SOC_PCNT_SUPPORTED    /* GB-Link merge: the ESP32-C3 has no pulse counter */
#include "driver/pulse_cnt.h"
#endif
#include "hal/gpio_ll.h"

/* SI and SO are named from this board's side, as on the GB-Link. */
#define PIN_SC CONFIG_UDS_LINK_PORT_SC_GPIO
#define PIN_SO CONFIG_UDS_LINK_PORT_SO_GPIO /* this board's serial out: to the console's SI */
#define PIN_SI CONFIG_UDS_LINK_PORT_SI_GPIO /* this board's serial in: from the console's SO */
#define PIN_SD CONFIG_UDS_LINK_PORT_SD_GPIO /* unused by a Game Boy's link: held as a plain input */
#define PIN_SENSE CONFIG_UDS_LINK_PORT_SENSE_GPIO
#define CLOCK_HZ CONFIG_UDS_LINK_PORT_CLOCK_HZ

/* Two jobs on one GPIO would fight over it: menuconfig has to keep them apart. */
#define PIN_IS_LINE(p) ((p) == PIN_SC || (p) == PIN_SO || (p) == PIN_SI)
#if PIN_SC == PIN_SO || PIN_SC == PIN_SI || PIN_SO == PIN_SI
#error "CONFIG_UDS_LINK_PORT: SC, SI and SO need three different GPIOs"
#endif
#if PIN_SD >= 0 && PIN_IS_LINE(PIN_SD)
#error "CONFIG_UDS_LINK_PORT: SD shares a GPIO with SC, SI or SO"
#endif
#if PIN_SENSE >= 0 && (PIN_IS_LINE(PIN_SENSE) || PIN_SENSE == PIN_SD)
#error "CONFIG_UDS_LINK_PORT: the sense pin shares a GPIO with SC, SI, SO or SD"
#endif

/* How long linkport_clock_busy watches: a little more than one bit of a Game Boy's own 8192 Hz clock, so that a byte the other side
 * clocks is seen whichever half of a bit it is in. */
#define BUSY_WATCH_US 125
#define BUSY_SAMPLE_US 4

/* The sense pin reads the port's VCC through two equal resistors. Below OFF there is nothing; up to GB it is a GBA game's 3.3 V. */
#define SENSE_DIVIDER 2
#define SENSE_OFF_MV 1500
#define SENSE_GB_MV 4100

static bool s_enabled;
static uint32_t s_half_cycles; /* half a clock period, in CPU cycles */
static portMUX_TYPE s_byte_lock = portMUX_INITIALIZER_UNLOCKED;
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static adc_channel_t s_sense_channel;
static bool s_sense_ok;
static bool s_assume_power; /* GB-Link merge */

static void sense_init(void)
{
    if (PIN_SENSE < 0) return;
    adc_unit_t unit;
    if (adc_oneshot_io_to_channel(PIN_SENSE, &unit, &s_sense_channel) != ESP_OK || unit != ADC_UNIT_1) return; /* ADC2 is Wi-Fi's */
    const adc_oneshot_unit_init_cfg_t unit_config = {.unit_id = ADC_UNIT_1};
    if (adc_oneshot_new_unit(&unit_config, &s_adc) != ESP_OK) return;
    const adc_oneshot_chan_cfg_t channel_config = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (adc_oneshot_config_channel(s_adc, s_sense_channel, &channel_config) != ESP_OK) return;
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    const adc_cali_curve_fitting_config_t cali_config = {
        .unit_id = ADC_UNIT_1, .chan = s_sense_channel, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (adc_cali_create_scheme_curve_fitting(&cali_config, &s_cali) != ESP_OK) s_cali = NULL;
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    /* The classic ESP32 has no curve fitting: line fitting from the eFuse's calibration values (none burnt: uncalibrated, below). */
    const adc_cali_line_fitting_config_t cali_config = {
        .unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (adc_cali_create_scheme_line_fitting(&cali_config, &s_cali) != ESP_OK) s_cali = NULL;
#endif
    s_sense_ok = true;
}

esp_err_t linkport_init(void)
{
    if (gblink_port_used()) return gblink_port_init(); /* GB-Link merge: the port is a GB-Link's (gblink_port.h) */
    s_half_cycles = (uint32_t)((uint64_t)esp_rom_get_cpu_ticks_per_us() * 1000000u / (2u * CLOCK_HZ));
    if (!s_half_cycles) s_half_cycles = 1;
    /* Open drain, released (high) from the start and between bytes: the clock and this board's serial out. */
    const gpio_config_t outputs = {
        .pin_bit_mask = (1ULL << PIN_SC) | (1ULL << PIN_SO),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const gpio_config_t input = {
        .pin_bit_mask = 1ULL << PIN_SI,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, /* nobody there reads as 1s, as on a real cable */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_set_level(PIN_SC, 1);
    gpio_set_level(PIN_SO, 1);
    esp_err_t err = gpio_config(&outputs);
    if (err == ESP_OK) err = gpio_config(&input);
#if PIN_SD >= 0
    if (err == ESP_OK) {
        /* SD: an input with no pull, so this board never drives it or tips it either way. */
        const gpio_config_t sd = {
            .pin_bit_mask = 1ULL << PIN_SD,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        err = gpio_config(&sd);
    }
#endif
    if (err != ESP_OK) return err;
    sense_init();
    s_enabled = true;
    return ESP_OK;
}

bool linkport_enabled(void)
{
    if (gblink_port_used()) return gblink_port_enabled(); /* GB-Link merge */
    return s_enabled;
}

enum linkport_power linkport_power(uint32_t *millivolts)
{
    if (gblink_port_used()) return gblink_port_power(millivolts); /* GB-Link merge */
    if (millivolts) *millivolts = 0;
    if (!s_sense_ok) return LINKPORT_POWER_UNKNOWN;
    int raw = 0, mv = 0;
    if (adc_oneshot_read(s_adc, s_sense_channel, &raw) != ESP_OK) return LINKPORT_POWER_UNKNOWN;
    if (!s_cali || adc_cali_raw_to_voltage(s_cali, raw, &mv) != ESP_OK) mv = raw * 3100 / 4095; /* uncalibrated: roughly */
    const uint32_t port_mv = (uint32_t)mv * SENSE_DIVIDER;
    if (millivolts) *millivolts = port_mv;
    if (port_mv < SENSE_OFF_MV) return s_assume_power ? LINKPORT_POWER_UNKNOWN : LINKPORT_POWER_OFF; /* GB-Link merge */
    return port_mv < SENSE_GB_MV ? LINKPORT_POWER_GBA : LINKPORT_POWER_GB;
}

void linkport_assume_power(bool on) /* GB-Link merge */
{
    s_assume_power = on;
}

bool linkport_clock_busy(void)
{
    if (gblink_port_used()) return false; /* GB-Link merge: the GB-Link's clock line is not this board's to watch */
    const int64_t end = esp_timer_get_time() + BUSY_WATCH_US;
    do {
        if (!gpio_get_level(PIN_SC)) return true;
        esp_rom_delay_us(BUSY_SAMPLE_US);
    } while (esp_timer_get_time() < end);
    return false;
}

/* Spins until `cycles` after *mark, and moves *mark on: the edges keep their spacing whatever the GPIO calls cost. */
static inline void wait_from(uint32_t *mark, uint32_t cycles)
{
    *mark += cycles;
    while ((int32_t)((uint32_t)esp_cpu_get_cycle_count() - *mark) < 0) {
    }
}

uint8_t linkport_exchange(uint8_t out)
{
    if (gblink_port_used()) return gblink_port_exchange(out); /* GB-Link merge */
    /* The byte goes out as the GB-Link's Pico sends one: fast, push-pull, in one piece. At 8192 Hz a byte took a millisecond, and a
     * cartridge that re-armed its serial port in the middle of one (Pokemon re-arms in its serial interrupt, which waits behind the
     * frame's other work) shifted only its tail and lost its place in every byte after: the first hardware run read the cartridge's
     * FD padding rotated by a few bits (EF EF EF..., BF BF BF...) and the cartridge read ours the same way. A byte of a few tens of
     * microseconds is either missed whole or taken whole. Interrupts are held off for it so that nothing stretches it, and the
     * lines are driven both ways for crisp edges through the level shifter; between bytes they go back to open drain. */
    gpio_set_direction(PIN_SC, GPIO_MODE_INPUT_OUTPUT);
    gpio_set_direction(PIN_SO, GPIO_MODE_INPUT_OUTPUT);
    uint8_t in = 0;
    portENTER_CRITICAL(&s_byte_lock);
    uint32_t mark = (uint32_t)esp_cpu_get_cycle_count();
    for (int bit = 7; bit >= 0; --bit) {
        /* Falling edge: both sides put their bit out. Each reads the other's at the end of the low half, before the rising edge. */
        gpio_set_level(PIN_SC, 0);
        gpio_set_level(PIN_SO, (out >> bit) & 1);
        wait_from(&mark, s_half_cycles);
        in = (uint8_t)((in << 1) | (gpio_get_level(PIN_SI) & 1));
        gpio_set_level(PIN_SC, 1);
        wait_from(&mark, s_half_cycles);
    }
    gpio_set_level(PIN_SO, 1);
    portEXIT_CRITICAL(&s_byte_lock);
    gpio_set_direction(PIN_SC, GPIO_MODE_INPUT_OUTPUT_OD);
    gpio_set_direction(PIN_SO, GPIO_MODE_INPUT_OUTPUT_OD);
    return in;
}

void linkport_release(void)
{
    if (gblink_port_used()) { /* GB-Link merge */
        gblink_port_release();
        return;
    }
    if (!s_enabled) return;
    linkport_slave_stop(); /* GB-Link merge */
    linkport_answer(-1);
    gpio_set_level(PIN_SC, 1);
    gpio_set_level(PIN_SO, 1);
}

/* GB-Link merge: the slave's answer (linkport.h). The other side clocks at 8192 Hz (61 us a half period; 31 us in a GBC's double speed):
 * each edge is waited for, at most ANSWER_EDGE_US. The interrupt is at level 3, above the radio's, so that the falling edge that starts a
 * byte is not left waiting behind one of them. */
#define ANSWER_EDGE_US 500
#define SLAVE_QUEUE 64 /* a power of two */

static volatile int s_answer_byte = -1;
static volatile bool s_answer_installed, s_answer_new;
static volatile uint8_t s_answer_in;

/* The slave for a whole session (linkport_slave_start). The interrupt writes the exchanges in, the task takes them out. */
static volatile bool s_slave_on;
static volatile uint8_t s_slave_reply;
static volatile uint32_t s_slave_reply_after = UINT32_MAX;
static volatile uint32_t s_slave_count; /* exchanges so far */
static struct {
    uint8_t in, sent;
    bool set;
} s_slave_queue[SLAVE_QUEUE];
static volatile uint32_t s_slave_written, s_slave_read, s_slave_lost;
static void (*volatile s_slave_done)(void *context);
static void *volatile s_slave_context;

static bool answer_wait_sc(int level, uint32_t start, uint32_t limit)
{
    while (gpio_get_level(PIN_SC) != level) {
        if ((uint32_t)esp_cpu_get_cycle_count() - start > limit) return false;
    }
    return true;
}

/* The slave for a whole session takes one bit per falling edge of the other side's clock, and leaves the CPU free between them. A byte
 * waited out whole, as linkport_answer's is, held it for a millisecond, and inside a block a player 1 cartridge clocks one every 1.3 ms
 * or so: the radio and the idle task starved and the task watchdog fired. On a falling edge both sides put a bit out. The other side's
 * is on the line from that edge to the next, so it is read here too; ours has to be out before the rising edge half a period later.
 *
 * The pulse counter counts the falling edges as well, so the interrupt knows how many came since it last ran. An interrupt held off past
 * the next edge (two edges, one interrupt) then spoils the byte it is in, and no more: the bytes after it still begin on their own first
 * edge. Its time alone could not tell a missed edge from a late one. A byte never stops in its middle, so a quiet of SLAVE_QUIET_US
 * there means the count began inside one: the next edge begins a byte. */
#define SLAVE_COUNT_TOP 32000 /* the counter goes back to 0 there: a multiple of 8, under its 32767 */
#define SLAVE_COUNT_GLITCH_NS 200
#define SLAVE_QUIET_US 1000

static struct {
    uint8_t out, in;
    uint8_t bits;  /* of the byte so far */
    bool set;      /* `out` is the reply set for it */
    bool spoilt;   /* a bit of it was missed, or one of ours went out after the rising edge that reads it */
    uint32_t edge; /* the cycle count at the interrupt before */
} s_bit;
#if SOC_PCNT_SUPPORTED /* GB-Link merge: without a pulse counter (the ESP32-C3) the interrupt counts one edge each time it runs */
static pcnt_unit_handle_t s_count;
static int s_count_last;
#endif
static uint32_t s_quiet_cycles;
static volatile uint32_t s_slave_broken;
static volatile uint32_t s_edge_bit_min, s_edge_bit_max, s_edge_gap_min; /* cycles, since linkport_slave_edges */

static void IRAM_ATTR slave_push(uint8_t in, uint8_t sent, bool set)
{
    s_slave_count = s_slave_count + 1;
    const uint32_t written = s_slave_written;
    if (written - s_slave_read < SLAVE_QUEUE) {
        s_slave_queue[written % SLAVE_QUEUE].in = in;
        s_slave_queue[written % SLAVE_QUEUE].sent = sent;
        s_slave_queue[written % SLAVE_QUEUE].set = set;
        __sync_synchronize();
        s_slave_written = written + 1;
    } else {
        ++s_slave_lost;
    }
    void (*done)(void *context) = s_slave_done;
    if (done) done(s_slave_context);
}

static void IRAM_ATTR slave_begin(void)
{
    s_bit.set = s_slave_reply_after == s_slave_count;
    s_bit.out = s_bit.set ? s_slave_reply : 0xFE;
    s_bit.in = 0;
    s_bit.spoilt = false;
}

static void IRAM_ATTR slave_end(void)
{
    if (s_bit.bits < 8) {
        s_bit.in = (uint8_t)(s_bit.in << (8 - s_bit.bits));
        s_bit.spoilt = true;
    }
    s_bit.bits = 0;
    if (s_bit.spoilt) ++s_slave_broken;
    slave_push(s_bit.in, s_bit.out, s_bit.set);
}

static void IRAM_ATTR slave_edge(void)
{
    const uint32_t now = (uint32_t)esp_cpu_get_cycle_count();
    uint32_t edges = 1;
#if SOC_PCNT_SUPPORTED /* GB-Link merge */
    if (s_count) {
        int count = 0;
        pcnt_unit_get_count(s_count, &count);
        edges = (uint32_t)(count - s_count_last + SLAVE_COUNT_TOP) % SLAVE_COUNT_TOP;
        s_count_last = count;
        if (!edges) return; /* an edge the interrupt before took, having come after it */
    }
#endif
    const uint32_t since = now - s_bit.edge;
    s_bit.edge = now;
    if (edges == 1) {
        if (s_bit.bits && since > s_quiet_cycles) {
            slave_end();
        } else if (s_bit.bits) {
            if (since < s_edge_bit_min) s_edge_bit_min = since;
            if (since > s_edge_bit_max) s_edge_bit_max = since;
        } else if (s_slave_count && since < s_edge_gap_min) {
            s_edge_gap_min = since;
        }
    }
    /* The edges before this one came and went with the interrupt held off: their bits were neither put out nor read. */
    for (; edges > 1; --edges) {
        if (!s_bit.bits) slave_begin();
        s_bit.spoilt = true;
        s_bit.in = (uint8_t)(s_bit.in << 1);
        if (++s_bit.bits == 8) slave_end();
    }
    if (!s_bit.bits) slave_begin();
    gpio_ll_set_level(&GPIO, PIN_SO, (s_bit.out >> (7 - s_bit.bits)) & 1);
    if (gpio_ll_get_level(&GPIO, PIN_SC)) s_bit.spoilt = true;
    s_bit.in = (uint8_t)((s_bit.in << 1) | (gpio_ll_get_level(&GPIO, PIN_SI) & 1));
    if (++s_bit.bits == 8) slave_end();
}

/* The pulse counter on the clock line, counting its falling edges. Without one the interrupt counts one edge each time it runs. */
static void slave_count_init(void)
{
#if SOC_PCNT_SUPPORTED /* GB-Link merge */
    if (s_count) return;
    const pcnt_unit_config_t unit_config = {.low_limit = -1, .high_limit = SLAVE_COUNT_TOP};
    const pcnt_glitch_filter_config_t filter = {.max_glitch_ns = SLAVE_COUNT_GLITCH_NS};
    const pcnt_chan_config_t channel_config = {.edge_gpio_num = PIN_SC, .level_gpio_num = -1};
    pcnt_unit_handle_t unit = NULL;
    pcnt_channel_handle_t channel = NULL;
    if (pcnt_new_unit(&unit_config, &unit) != ESP_OK) return;
    if (pcnt_unit_set_glitch_filter(unit, &filter) == ESP_OK && pcnt_new_channel(unit, &channel_config, &channel) == ESP_OK &&
        pcnt_channel_set_edge_action(channel, PCNT_CHANNEL_EDGE_ACTION_HOLD, PCNT_CHANNEL_EDGE_ACTION_INCREASE) == ESP_OK &&
        pcnt_unit_add_watch_point(unit, SLAVE_COUNT_TOP) == ESP_OK && pcnt_unit_enable(unit) == ESP_OK && pcnt_unit_clear_count(unit) == ESP_OK && pcnt_unit_start(unit) == ESP_OK) {
        s_count = unit;
        return;
    }
    if (channel) pcnt_del_channel(channel);
    pcnt_del_unit(unit);
#endif
}

static void IRAM_ATTR answer_isr(void *arg)
{
    (void)arg;
    if (s_slave_on) {
        slave_edge();
        return;
    }
    /* The clock is still low just after the falling edge that starts the other side's byte. High: an edge of this board's own byte (its
     * interrupt held off until the byte was over), or a later one of a byte already answered. */
    if (gpio_get_level(PIN_SC)) return;
    const int byte = s_answer_byte;
    if (byte < 0) return;
    const uint32_t limit = esp_rom_get_cpu_ticks_per_us() * ANSWER_EDGE_US;
    uint8_t in = 0;
    bool whole = true;
    portENTER_CRITICAL_ISR(&s_byte_lock);
    gpio_set_level(PIN_SO, (byte >> 7) & 1);
    for (int bit = 7; bit >= 0; --bit) {
        /* Both sides read on the rising edge and put their next bit out on the falling one. */
        if (!answer_wait_sc(1, (uint32_t)esp_cpu_get_cycle_count(), limit)) { whole = false; break; }
        in = (uint8_t)((in << 1) | (gpio_get_level(PIN_SI) & 1));
        if (!bit) break;
        if (!answer_wait_sc(0, (uint32_t)esp_cpu_get_cycle_count(), limit)) { whole = false; break; }
        gpio_set_level(PIN_SO, (byte >> (bit - 1)) & 1);
    }
    gpio_set_level(PIN_SO, 1);
    portEXIT_CRITICAL_ISR(&s_byte_lock);
    if (!whole) return;
    s_answer_in = in;
    s_answer_new = true;
}

static bool answer_install(void)
{
    if (s_answer_installed) return true;
    const esp_err_t service = gpio_install_isr_service(ESP_INTR_FLAG_LEVEL3);
    if (service != ESP_OK && service != ESP_ERR_INVALID_STATE) return false;
    if (gpio_set_intr_type(PIN_SC, GPIO_INTR_NEGEDGE) != ESP_OK || gpio_isr_handler_add(PIN_SC, answer_isr, NULL) != ESP_OK) return false;
    s_answer_installed = true;
    return true;
}

void linkport_answer(int byte)
{
    if (gblink_port_used()) { /* GB-Link merge */
        gblink_port_answer(byte);
        return;
    }
    if (!s_enabled) return;
    if (byte < 0) {
        s_answer_byte = -1;
        if (s_answer_installed && !s_slave_on) gpio_intr_disable(PIN_SC);
        return;
    }
    if (s_answer_byte == (byte & 0xFF)) return; /* already answering with it */
    if (!answer_install()) return;
    s_answer_new = false;
    s_answer_byte = byte & 0xFF;
    gpio_intr_enable(PIN_SC);
}

void linkport_slave_start(void (*done)(void *context), void *context)
{
    if (!s_enabled || !answer_install()) return;
    gpio_intr_disable(PIN_SC);
    s_slave_done = done;
    s_slave_context = context;
    s_slave_count = 0;
    s_slave_reply_after = UINT32_MAX;
    s_slave_written = s_slave_read = 0;
    s_slave_lost = 0;
    s_slave_broken = 0;
    s_bit.bits = 0;
    s_edge_bit_min = s_edge_gap_min = UINT32_MAX;
    s_edge_bit_max = 0;
    s_quiet_cycles = esp_rom_get_cpu_ticks_per_us() * SLAVE_QUIET_US;
    slave_count_init();
#if SOC_PCNT_SUPPORTED /* GB-Link merge */
    if (s_count) pcnt_unit_get_count(s_count, &s_count_last);
#endif
    gpio_set_level(PIN_SO, 1);
    s_slave_on = true;
    gpio_intr_enable(PIN_SC);
}

void linkport_slave_stop(void)
{
    if (!s_slave_on) return;
    s_slave_on = false;
    s_slave_done = NULL;
    if (s_answer_byte < 0) gpio_intr_disable(PIN_SC);
}

void linkport_slave_reply(uint8_t byte, uint32_t after)
{
    /* Its first bit goes out on the byte's first falling edge. Not before: the byte before is counted at its last falling edge, and the
     * other side reads that byte's last bit on the rising edge after it. */
    s_slave_reply = byte;
    __sync_synchronize();
    s_slave_reply_after = after;
}

bool linkport_slave_take(uint8_t *in, uint8_t *sent, bool *set)
{
    const uint32_t read = s_slave_read;
    if (read == s_slave_written) return false;
    __sync_synchronize();
    *in = s_slave_queue[read % SLAVE_QUEUE].in;
    *sent = s_slave_queue[read % SLAVE_QUEUE].sent;
    *set = s_slave_queue[read % SLAVE_QUEUE].set;
    s_slave_read = read + 1;
    return true;
}

uint32_t linkport_slave_lost(void)
{
    return s_slave_lost;
}

uint32_t linkport_slave_broken(void)
{
    return s_slave_broken;
}

void linkport_slave_edges(uint32_t *bit_min_us, uint32_t *bit_max_us, uint32_t *gap_min_us)
{
    const uint32_t per_us = esp_rom_get_cpu_ticks_per_us();
    const uint32_t bit_min = s_edge_bit_min, bit_max = s_edge_bit_max, gap_min = s_edge_gap_min;
    s_edge_bit_min = s_edge_gap_min = UINT32_MAX;
    s_edge_bit_max = 0;
    *bit_min_us = bit_min == UINT32_MAX ? 0 : bit_min / per_us;
    *bit_max_us = bit_max / per_us;
    *gap_min_us = gap_min == UINT32_MAX ? 0 : gap_min / per_us;
}

bool linkport_answer_taken(uint8_t *in)
{
    if (gblink_port_used()) return gblink_port_answer_taken(in); /* GB-Link merge */
    if (!s_answer_new) return false;
    s_answer_new = false;
    *in = s_answer_in;
    return true;
}

#else /* !CONFIG_UDS_LINK_PORT */

esp_err_t linkport_init(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

bool linkport_enabled(void)
{
    return false;
}

enum linkport_power linkport_power(uint32_t *millivolts)
{
    if (millivolts) *millivolts = 0;
    return LINKPORT_POWER_UNKNOWN;
}

void linkport_assume_power(bool on) /* GB-Link merge */
{
    (void)on;
}

bool linkport_clock_busy(void)
{
    return false;
}

uint8_t linkport_exchange(uint8_t out)
{
    (void)out;
    return 0xFF;
}

void linkport_release(void)
{
}

void linkport_answer(int byte)
{
    (void)byte;
}

bool linkport_answer_taken(uint8_t *in)
{
    (void)in;
    return false;
}

void linkport_slave_start(void (*done)(void *context), void *context)
{
    (void)done;
    (void)context;
}

void linkport_slave_stop(void)
{
}

void linkport_slave_reply(uint8_t byte, uint32_t after)
{
    (void)byte;
    (void)after;
}

bool linkport_slave_take(uint8_t *in, uint8_t *sent, bool *set)
{
    (void)in;
    (void)sent;
    (void)set;
    return false;
}

uint32_t linkport_slave_lost(void)
{
    return 0;
}

uint32_t linkport_slave_broken(void)
{
    return 0;
}

void linkport_slave_edges(uint32_t *bit_min_us, uint32_t *bit_max_us, uint32_t *gap_min_us)
{
    *bit_min_us = *bit_max_us = *gap_min_us = 0;
}

#endif
