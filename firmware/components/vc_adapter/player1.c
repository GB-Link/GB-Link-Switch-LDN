/* The cartridge as player 1 (player1.h). */
#include "player1.h"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "linkport.h"
#include <mgba/internal/gb/sio/uds-wire.h>

#define TASK_STACK 6144 /* the wire formats its trace lines on it */
#define TASK_PRIORITY (configMAX_PRIORITIES - 1)
#define UNITS 1024 /* each way; a power of two, more than a block */
#define TRACE_LINES 16
#define TRACE_LENGTH 160
/* The cartridge's offers at a receptionist come once a frame. */
#define OFFER_GAP_MIN_MS 8
#define OFFER_GAP_MAX_MS 40
#define OFFERS 3
#define NO_DATA 0xFE
#define OFFER 0x01

struct queue {
    uint8_t bytes[UNITS];
    volatile uint32_t written, read;
};

static struct {
    TaskHandle_t task;
    volatile bool on;
    volatile bool busy; /* the task is in the wire */
    struct UDSWire *wire;
    uint8_t sync;
    uint32_t start_ms;
    bool replayed;
    struct UDSUnitPort own; /* the wire's port before the task had it */
    volatile bool ready;
    struct queue in, out; /* the 3DS's units to the wire, the wire's to the 3DS */
    char trace[TRACE_LINES][TRACE_LENGTH];
    volatile uint32_t trace_written, trace_read;
    uint32_t taken; /* exchanges taken from the link port */
    uint32_t offers;
    uint32_t offer_ms;
    volatile bool restarted;
    volatile uint32_t last_exchange_ms;
    volatile uint32_t late, mismatched;
} s_p1;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000) - s_p1.start_ms;
}

static bool queue_put(struct queue *queue, uint8_t byte)
{
    const uint32_t written = queue->written;
    if (written - queue->read >= UNITS) return false;
    queue->bytes[written % UNITS] = byte;
    __sync_synchronize();
    queue->written = written + 1;
    return true;
}

static bool queue_peek(struct queue *queue, uint8_t *byte)
{
    const uint32_t read = queue->read;
    if (read == queue->written) return false;
    __sync_synchronize();
    *byte = queue->bytes[read % UNITS];
    return true;
}

static void queue_drop(struct queue *queue)
{
    if (queue->read != queue->written) queue->read = queue->read + 1;
}

/* The wire's unit port: the queues, in place of the session the wrapper's task owns. */

static bool port_ready(void *context)
{
    (void)context;
    return s_p1.ready;
}

static bool port_queue(void *context, uint8_t byte)
{
    (void)context;
    return queue_put(&s_p1.out, byte);
}

static void port_flush(void *context)
{
    (void)context; /* the wrapper's task sends what is queued on its next pass */
}

static bool port_pop(void *context, uint8_t *byte)
{
    (void)context;
    if (!queue_peek(&s_p1.in, byte)) return false;
    queue_drop(&s_p1.in);
    return true;
}

static bool port_peek(void *context, uint8_t *byte)
{
    (void)context;
    return queue_peek(&s_p1.in, byte);
}

static size_t port_waiting(void *context)
{
    (void)context;
    return s_p1.in.written - s_p1.in.read;
}

static void port_trace(void *context, const char *line)
{
    (void)context;
    const uint32_t written = s_p1.trace_written;
    if (written - s_p1.trace_read >= TRACE_LINES) return;
    strncpy(s_p1.trace[written % TRACE_LINES], line, TRACE_LENGTH - 1);
    s_p1.trace[written % TRACE_LINES][TRACE_LENGTH - 1] = 0;
    __sync_synchronize();
    s_p1.trace_written = written + 1;
}

/* The session is up: the wire is told what the cartridge did with the board before it, as cart_first_replay in gbwrap.c (the offer the
 * board answered, the zero byte after it, the sync's first and last loops), and waits at the end of the sync for the 3DS's side. The
 * cartridge goes on clocking its menu byte meanwhile, and the wire takes it once that side is done. */
static void replay(uint32_t now)
{
    udsWireExchanged(s_p1.wire, now, OFFER);
    udsWireExchanged(s_p1.wire, now, 0x00);
    udsWireExchanged(s_p1.wire, now, s_p1.sync);
    for (int i = 0; i < UDS_WIRE_LOOP3_ZEROS; ++i) udsWireExchanged(s_p1.wire, now, 0x00);
    s_p1.replayed = true;
    port_trace(NULL, "player 1: the cartridge's sync with the board is told to the wire; the 3DS's side of it runs now");
}

/* A cartridge back at a receptionist clocks its offer once a frame, and nothing else. */
static void watch_offers(uint8_t in, uint32_t now)
{
    if (in != OFFER || s_p1.wire->blockStoring) {
        s_p1.offers = 0;
        return;
    }
    const uint32_t gap = now - s_p1.offer_ms;
    s_p1.offers = s_p1.offers && gap >= OFFER_GAP_MIN_MS && gap <= OFFER_GAP_MAX_MS ? s_p1.offers + 1 : 1;
    s_p1.offer_ms = now;
    if (s_p1.offers >= OFFERS) s_p1.restarted = true;
}

static void exchanged(uint8_t in, uint8_t sent, bool set, uint32_t now)
{
    struct UDSWire *wire = s_p1.wire;
    ++s_p1.taken;
    s_p1.last_exchange_ms = now;
    /* The reply that went out is the wire's preload of the moment it was set. Should a poll have changed it since (a 3DS unit come
     * in), an FE that went out is an exchange with no unit, which the wire can be told; anything else is counted. */
    const uint8_t preload = udsWirePreload(wire);
    if (!set) {
        ++s_p1.late;
        udsWireNoReply(wire);
    } else if (sent != preload) {
        if (sent == NO_DATA) {
            udsWireNoReply(wire);
        } else {
            ++s_p1.mismatched;
        }
    }
    udsWireExchanged(wire, now, in);
    watch_offers(in, now);
}

static void done_from_isr(void *context)
{
    (void)context;
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_p1.task, &woken);
    portYIELD_FROM_ISR(woken);
}

/* One wake of the task: the exchanges since the last, the wire's poll, and the reply to the next exchange. */
static void pass(void)
{
    const uint32_t now = now_ms();
    uint8_t in, sent;
    bool set;
    while (linkport_slave_take(&in, &sent, &set)) exchanged(in, sent, set, now);
    udsWirePoll(s_p1.wire, now);
    if (!s_p1.replayed && s_p1.wire->phase == UDS_WIRE_ROLE) replay(now);
    linkport_slave_reply(udsWirePreload(s_p1.wire), s_p1.taken);
}

static void task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, s_p1.on ? 1 : portMAX_DELAY);
        s_p1.busy = true;
        __sync_synchronize();
        if (s_p1.on) pass();
        s_p1.busy = false;
    }
}

void player1_init(void)
{
    if (s_p1.task) return;
    xTaskCreate(task, "player1", TASK_STACK, NULL, TASK_PRIORITY, &s_p1.task);
}

void player1_start(struct UDSWire *wire, uint8_t sync, uint32_t start_ms)
{
    if (!s_p1.task) return;
    player1_stop();
    s_p1.wire = wire;
    s_p1.own = wire->inner;
    wire->inner = (struct UDSUnitPort){
        .context = NULL,
        .ready = port_ready,
        .queue = port_queue,
        .flush = port_flush,
        .pop = port_pop,
        .peek = port_peek,
        .waiting = port_waiting,
        .trace = s_p1.own.trace ? port_trace : NULL,
    };
    udsWireSetMaster(wire, true);
    s_p1.sync = sync;
    s_p1.start_ms = start_ms;
    s_p1.replayed = false;
    s_p1.in.written = s_p1.in.read = 0;
    s_p1.out.written = s_p1.out.read = 0;
    s_p1.trace_written = s_p1.trace_read = 0;
    s_p1.taken = 0;
    s_p1.offers = 0;
    s_p1.restarted = false;
    s_p1.last_exchange_ms = now_ms();
    s_p1.late = s_p1.mismatched = 0;
    __sync_synchronize();
    s_p1.on = true;
    linkport_slave_start(done_from_isr, NULL);
    xTaskNotifyGive(s_p1.task);
}

void player1_stop(void)
{
    if (!s_p1.on) return;
    s_p1.on = false;
    linkport_slave_stop();
    __sync_synchronize();
    while (s_p1.busy) vTaskDelay(1); /* on two cores the task may be in the wire right now */
    s_p1.wire->inner = s_p1.own;
    udsWireSetMaster(s_p1.wire, false);
}

bool player1_running(void)
{
    return s_p1.on;
}

void player1_set_ready(bool ready)
{
    s_p1.ready = ready;
}

bool player1_put(uint8_t unit)
{
    return queue_put(&s_p1.in, unit);
}

bool player1_peek(uint8_t *unit)
{
    return queue_peek(&s_p1.out, unit);
}

void player1_drop(void)
{
    queue_drop(&s_p1.out);
}

bool player1_trace(char *line, size_t size)
{
    const uint32_t read = s_p1.trace_read;
    if (read == s_p1.trace_written || !size) return false;
    __sync_synchronize();
    strncpy(line, s_p1.trace[read % TRACE_LINES], size - 1);
    line[size - 1] = 0;
    s_p1.trace_read = read + 1;
    return true;
}

bool player1_restarted(void)
{
    return s_p1.restarted;
}

uint32_t player1_quiet_ms(void)
{
    return now_ms() - s_p1.last_exchange_ms;
}

void player1_counts(struct player1_counts *counts)
{
    counts->exchanges = s_p1.taken;
    counts->late = s_p1.late;
    counts->mismatched = s_p1.mismatched;
    counts->lost = linkport_slave_lost();
    counts->broken = linkport_slave_broken();
    linkport_slave_edges(&counts->bit_min_us, &counts->bit_max_us, &counts->gap_min_us);
}
