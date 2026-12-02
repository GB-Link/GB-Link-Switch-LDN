#pragma once

/* The board's status LED (CONFIG_BRIDGE_STATUS_LED_GPIO; none when -1). */
typedef enum {
    STATUS_LED_OFF,
    STATUS_LED_SEARCHING, /* blinks */
    STATUS_LED_PARTNER,   /* lit for a few seconds from the moment it is shown, then off */
} status_led_t;

/* Call often (every few tens of milliseconds): the blink and the timeout run from these calls. */
void status_led_show(status_led_t state);
