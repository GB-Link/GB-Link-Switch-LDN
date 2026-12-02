#include "status_led.h"

#include <stdbool.h>
#include <stdint.h>

#include "sdkconfig.h"

#if CONFIG_BRIDGE_STATUS_LED_GPIO >= 0
#include "driver/gpio.h"
#include "esp_timer.h"

#define BLINK_HALF_MS 500
#define PARTNER_LIT_MS 3000

#if CONFIG_BRIDGE_STATUS_LED_ACTIVE_LOW
#define LIT_LEVEL 0
#else
#define LIT_LEVEL 1
#endif

void status_led_show(status_led_t state)
{
    static bool ready, lit;
    static status_led_t shown;
    static int64_t since_ms;
    const int64_t now_ms = esp_timer_get_time() / 1000;
    if (!ready) {
        gpio_reset_pin(CONFIG_BRIDGE_STATUS_LED_GPIO);
        gpio_set_level(CONFIG_BRIDGE_STATUS_LED_GPIO, !LIT_LEVEL);
        gpio_set_direction(CONFIG_BRIDGE_STATUS_LED_GPIO, GPIO_MODE_OUTPUT);
        ready = true;
        shown = STATUS_LED_OFF;
        lit = false;
    }
    if (state != shown) {
        shown = state;
        since_ms = now_ms;
    }
    bool want = false;
    if (state == STATUS_LED_SEARCHING) want = (now_ms - since_ms) / BLINK_HALF_MS % 2 == 0;
    else if (state == STATUS_LED_PARTNER) want = now_ms - since_ms < PARTNER_LIT_MS;
    if (want == lit) return;
    lit = want;
    gpio_set_level(CONFIG_BRIDGE_STATUS_LED_GPIO, lit ? LIT_LEVEL : !LIT_LEVEL);
}

#else

void status_led_show(status_led_t state) { (void)state; }

#endif
