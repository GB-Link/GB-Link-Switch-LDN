#include "board_mode.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ldn_wire.h"
#include "transport.h"
#define printf ldn_wire_printf

static const char *const kNames[] = {"LDN", "UDS", "WA", "GB"};

/* Survives a software restart, not a power-up: the mode a client asked for, and for the 3DS mode whether a 3DS's room was heard
   (REQUEST_ROOM) with the Game Boy behind a GB-Link (REQUEST_GBLINK). */
#define REQUEST_MAGIC 0x4D4F4400u
#define REQUEST_ROOM 0x40u
#define REQUEST_GBLINK 0x80u
#define REQUEST_MODE(request) ((request) & 0xFFu & ~(REQUEST_ROOM | REQUEST_GBLINK))
static RTC_NOINIT_ATTR uint32_t s_request;

static board_mode_t s_current = BOARD_MODE_LDN;
static bool s_for_room, s_gblink;

const char *board_mode_name(board_mode_t mode)
{
    return (unsigned)mode < sizeof(kNames) / sizeof(kNames[0]) ? kNames[mode] : "?";
}

bool board_mode_parse(const char *name, board_mode_t *mode)
{
    for (unsigned i = 0; i < sizeof(kNames) / sizeof(kNames[0]); ++i)
        if (!strcmp(name, kNames[i])) { *mode = (board_mode_t)i; return true; }
    return false;
}

board_mode_t board_mode_current(void) { return s_current; }
void board_mode_set_current(board_mode_t mode) { s_current = mode; }

bool board_mode_take_request(board_mode_t *mode)
{
    const uint32_t request = s_request;
    s_request = 0;
    const uint32_t asked = REQUEST_MODE(request);
    if ((request & 0xFFFFFF00u) != REQUEST_MAGIC || asked > BOARD_MODE_GB) return false;
    *mode = (board_mode_t)asked;
    s_for_room = asked == BOARD_MODE_UDS && (request & REQUEST_ROOM);
    s_gblink = s_for_room && (request & REQUEST_GBLINK);
    return true;
}

bool board_mode_for_3ds_room(void) { return s_for_room; }
bool board_mode_gblink(void) { return s_gblink; }

static void __attribute__((noreturn)) restart(uint32_t request, const char *note)
{
    s_request = request;
    printf("LDN_MODE_RESTART %s%s\n", board_mode_name((board_mode_t)REQUEST_MODE(request)), note);
    bridge_transport_flush();
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}

void board_mode_restart_into(board_mode_t mode)
{
    restart(REQUEST_MAGIC | (uint32_t)mode, "");
}

void board_mode_restart_for_3ds_room(bool gblink)
{
    restart(REQUEST_MAGIC | REQUEST_ROOM | (gblink ? REQUEST_GBLINK : 0) | (uint32_t)BOARD_MODE_UDS,
            gblink ? " 3DS-room GB-Link" : " 3DS-room");
}
