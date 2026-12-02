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

/* Survives a software restart, not a power-up: the mode a client asked for. */
#define REQUEST_MAGIC 0x4D4F4400u
static RTC_NOINIT_ATTR uint32_t s_request;

static board_mode_t s_current = BOARD_MODE_LDN;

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
    if ((request & 0xFFFFFF00u) != REQUEST_MAGIC || (request & 0xFF) > BOARD_MODE_GB) return false;
    *mode = (board_mode_t)(request & 0xFF);
    return true;
}

void board_mode_restart_into(board_mode_t mode)
{
    s_request = REQUEST_MAGIC | (uint32_t)mode;
    printf("LDN_MODE_RESTART %s\n", board_mode_name(mode));
    bridge_transport_flush();
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}
