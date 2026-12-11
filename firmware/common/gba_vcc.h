#pragma once
/* Link port pin 1: 3.3 V while the GBA runs a GBA game, 5 V with a Game Boy or Game Boy
   Color cartridge. With CONFIG_BRIDGE_GBA_VCC_GPIO wired to pin 1 through a divider, the
   bridge prints LDN_GBA_VCC at boot and whenever pin 1 moves between off, 3.3 V and 5 V. */
#include <stdint.h>

typedef enum {
    GBA_VCC_UNWIRED = -1,   /* no sense GPIO, or one that nothing is wired to */
    GBA_VCC_OFF = 0,
    GBA_VCC_GBA = 1,        /* 3.3 V: a GBA game */
    GBA_VCC_GB = 2,         /* 5 V: a Game Boy or Game Boy Color game */
} gba_vcc_state_t;

void gba_vcc_start(void);
/* Pin 1 now, for the choice made at power-up. A sense GPIO that nothing is wired to floats:
   read once against the internal pull-up and once against the pull-down, it follows each,
   where the divider on pin 1 holds it within a few tenths of a volt. */
gba_vcc_state_t gba_vcc_boot_state(void);
void gba_vcc_poll(int64_t now_us);
/* Pin 1 as last settled (gba_vcc_poll), UNWIRED with nothing to read it. */
gba_vcc_state_t gba_vcc_now(void);
/* Prints pin 1 now as an LDN_GBA_VCC line (for LDN_INFO). */
void gba_vcc_report(void);
/* Lets go of the ADC, for the Virtual Console mode, whose link port reads pin 1 itself. */
void gba_vcc_stop(void);
