#include "vc_mode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps_init.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board_mode.h"
#include "gba_vcc.h"
#include "gbl_link.h"
#include "ldn_control.h"
#include "ldn_keys.h"
#include "ldn_wire.h"
#include "sdkconfig.h"
#include "status_led.h"
#include "transport.h"
#define printf ldn_wire_printf

#if CONFIG_UDS_LINK_PORT
#include "diag.h"
#include "gbwrap.h"
#include "keys.h"
#include "linkport.h"
#include "radio.h"
#include "uds_wire.h"

bool vc_mode_supported(void) { return true; }

/* The Switch side's static data (main/linker.lf), idle in this mode. */
extern char _ldn_bridge_bss_start[], _ldn_bridge_bss_end[];

/* Hands the Switch side's static data to the heap, as VC-Adapter's merged firmware does. The
   markers need not be aligned and the heap takes only an aligned block, so the block is
   rounded inwards. */
static size_t reclaim_switch_ram(esp_err_t *result)
{
    const intptr_t align = 16;
    const intptr_t start = ((intptr_t)_ldn_bridge_bss_start + align - 1) & ~(align - 1);
    const intptr_t end = (intptr_t)_ldn_bridge_bss_end & ~(align - 1);
    if (end <= start) { *result = ESP_ERR_INVALID_STATE; return 0; }
    *result = heap_caps_add_region(start, end);
    return *result == ESP_OK ? (size_t)(end - start) : 0;
}

/* Frames the radio received, from the Wi-Fi task: the wrapper's while it runs. */
static bool radio_event(uint8_t type, const uint8_t *payload, size_t length)
{
    return type == UDS_EVT_RX && gbwrap_active() ? gbwrap_sink_rx(payload, length) : true;
}

/* The wrapper's frames for a PC host. This board has none (no HELLO ever reaches the wrapper),
   and on its own the wrapper sends nothing. */
static void wrapper_send(uint8_t type, uint8_t seq, const uint8_t *payload, size_t length)
{
    (void)type; (void)seq; (void)payload; (void)length;
}

static const char *stage_name(uint8_t stage)
{
    static const char *const kNames[] = {"scanning", "joining", "joined", "setup",    "closed",   "cable-down", "roles",
                                         "linked",   "sync",    "menu",   "data",     "waiting",  "answered",   "hosting"};
    return stage < sizeof(kNames) / sizeof(kNames[0]) ? kNames[stage] : "?";
}

/* One line whenever the wrapper moves on: started or stopped, its stage, its generation, its channel. Scanning hops channels every
   few hundred milliseconds, so there the channel is left out; before the radio starts there is none. */
static void report_status(const gbwrap_status_t *status)
{
    static gbwrap_status_t shown;
    static bool any;
    const gbwrap_status_t now = *status;
    const bool hopping = now.stage == GBWRAP_SCANNING || now.stage == GBWRAP_WAITING || now.stage == GBWRAP_ANSWERED;
    if (any && now.active == shown.active && now.stage == shown.stage && now.gen == shown.gen &&
        (hopping || now.channel == shown.channel))
        return;
    any = true;
    shown = now;
    if (!now.active) { printf("VC_STATUS idle\n"); return; }
    if (now.stage == GBWRAP_WAITING || now.stage == GBWRAP_ANSWERED) printf("VC_STATUS %s\n", stage_name(now.stage));
    else if (now.stage == GBWRAP_SCANNING) printf("VC_STATUS scanning gen=%u\n", now.gen);
    else printf("VC_STATUS %s ch=%u gen=%u\n", stage_name(now.stage), now.channel, now.gen);
}

/* The LED: off until the cartridge has talked to its receptionist, blinking while the board looks for its partner, hosts a room
   for one, or connects, then lit for a few seconds once the session is up. */
static status_led_t led_state(const gbwrap_status_t *status)
{
    if (!status->active) return STATUS_LED_OFF;
    switch (status->stage)
    {
    case GBWRAP_WAITING: return STATUS_LED_OFF;
    case GBWRAP_CABLE_DOWN:
    case GBWRAP_ROLES:
    case GBWRAP_LINKED:
    case GBWRAP_SYNC:
    case GBWRAP_MENU:
    case GBWRAP_DATA: return STATUS_LED_PARTNER;
    default: return STATUS_LED_SEARCHING;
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

static void command(const char *line)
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
        printf("LDN_MODE UDS\n");
        report_pin1();
        return;
    }
    if (!strcmp(line, "LDN_MODE")) { printf("LDN_MODE UDS\n"); return; }
    if (!strncmp(line, "LDN_MODE ", 9))
    {
        board_mode_t mode;
        if (!board_mode_parse(line + 9, &mode)) { printf("LDN_ERROR UNKNOWN_MODE\n"); return; }
        if (mode == BOARD_MODE_UDS) { printf("LDN_MODE UDS\n"); return; }
        if (mode == BOARD_MODE_WA) { printf("LDN_ERROR MODE_UNAVAILABLE WA\n"); return; }
        if (mode == BOARD_MODE_GB) { printf("LDN_MODE GB\n"); gbl_request_gb(); return; }
        board_mode_restart_into(mode);
    }
    if (ldn_control_key_command(line)) return;
    printf("LDN_ERROR UNKNOWN_COMMAND\n");
}

/* GB mode takes the link port: the wrapper stops (its radio with it) and does not start again
   on its own. */
static void release_wrapper(void)
{
    gbwrap_host_hello();
    vTaskDelay(pdMS_TO_TICKS(50));
    for (int i = 0; i < 100 && gbwrap_active(); ++i) vTaskDelay(pdMS_TO_TICKS(10));
    linkport_release();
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
        if (ldn_wire_active()) { ldn_wire_feed(bytes[i], command); continue; }
        if (bytes[i] == '\r') continue;
        if (bytes[i] == '\n')
        {
            line[used] = 0;
            if (!overflow) command(line);
            else printf("LDN_ERROR LINE_TOO_LONG\n");
            used = 0;
            overflow = false;
        }
        else if (used < sizeof(line) - 1) line[used++] = (char)bytes[i];
        else overflow = true;
    }
    /* A key line holds the key: clear it once handled. */
    if (n > 0 && used == 0) memset(line, 0, sizeof(line));
}

void vc_mode_run(void)
{
    bridge_transport_init();
    /* From here the link port reads pin 1. */
    gba_vcc_stop();
    esp_err_t reclaimed;
    diag_set_reclaimed(reclaim_switch_ram(&reclaimed), reclaimed);
    keys_init();
    /* The radio starts and stops with each cartridge: the Wi-Fi driver's notes about it are not for this console. */
    esp_log_level_set("wifi", ESP_LOG_WARN);
    radio_init(radio_event);
    /* Starts on its own once the 3DS key is stored and a Game Boy is on the port. */
    gbwrap_init(wrapper_send);
    printf("LDN_MODE UDS\n");
    if (!ldn_keys_has_3ds()) printf("VC_STATUS no 3DS key: store it with LDN_KEY %s\n", LDN_KEY_3DS);
    for (;;)
    {
        poll_console();
        gbl_service(release_wrapper);
        gbwrap_status_t status;
        gbwrap_get_status(&status);
        report_status(&status);
        status_led_show(led_state(&status));
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

#else

bool vc_mode_supported(void) { return false; }
void vc_mode_run(void) { abort(); }

#endif
