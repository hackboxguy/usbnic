/* SPDX-License-Identifier: Apache-2.0 */
#include "led.h"

#include "hardware/pio.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include "board.h"
#include "usbnic_config.h"
#include "stats.h"
#include "ws2812.pio.h"

static PIO led_pio = pio0;
static uint led_sm;
static uint32_t last_rgb = 0xFFFFFFFF;

static void led_put(uint8_t r, uint8_t g, uint8_t b) {
    uint32_t rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    if (rgb == last_rgb) return;
    last_rgb = rgb;
#if USBNIC_LED_ORDER_RGB
    uint32_t w = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
#else
    uint32_t w = ((uint32_t)g << 16) | ((uint32_t)r << 8) | b;
#endif
    if (!pio_sm_is_tx_fifo_full(led_pio, led_sm))
        pio_sm_put(led_pio, led_sm, w << 8u);
}

void led_init(void) {
    uint offset = pio_add_program(led_pio, &ws2812_program);
    led_sm = pio_claim_unused_sm(led_pio, true);
    ws2812_program_init(led_pio, led_sm, offset, PICO_DEFAULT_WS2812_PIN, 800000);
    const uint8_t L = USBNIC_LED_LEVEL;
    led_put(L, 0, 0); sleep_ms(300);
    led_put(0, L, 0); sleep_ms(300);
    led_put(0, 0, L); sleep_ms(300);
    led_put(0, 0, 0);
}

void led_task(void) {
    const uint8_t L = USBNIC_LED_LEVEL;
    uint32_t now = to_ms_since_boot(get_absolute_time());

    if (!tud_mounted()) {
        if ((now / 500) & 1) led_put(L, 0, 0); else led_put(0, 0, 0);
    } else if (!g_stats.lease_active) {
        led_put(L, L / 2, 0);
    } else if (now - g_stats.last_http_ms < 150) {
        if ((now / 40) & 1) led_put(0, 0, L); else led_put(0, L / 3, 0);
    } else {
        led_put(0, L, 0);
    }
}
