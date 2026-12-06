/* SPDX-License-Identifier: Apache-2.0 */
#include "led.h"

#include <stdlib.h>

#include "hardware/dma.h"
#include "hardware/pio.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include "board.h"
#include "usbnic_config.h"
#include "stats.h"
#include "ws2812.pio.h"

#include "usbnic/port.h"

#if !USBNIC_LED_WS2812 && !defined(USBNIC_LED_PIN)
#error "board.h: USBNIC_LED_WS2812 (WS2812 status LED) or USBNIC_LED_PIN (a plain LED, active high)"
#endif

static PIO led_pio = pio0;
static uint led_sm, led_offset;
static bool pio_loaded;
static uint32_t last_rgb = 0xFFFFFFFF;
static bool override_on;
static uint8_t override_rgb[3];

static void led_put(uint8_t r, uint8_t g, uint8_t b) {
    uint32_t rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    if (rgb == last_rgb) return;
    last_rgb = rgb;
#if !USBNIC_LED_WS2812
#ifndef USBNIC_EXP_LED_OFF
    gpio_put(USBNIC_LED_PIN, rgb != 0);             /* a plain LED: any colour is on */
#endif
    return;
#endif
#if USBNIC_LED_ORDER_RGB
    uint32_t w = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
#else
    uint32_t w = ((uint32_t)g << 16) | ((uint32_t)r << 8) | b;
#endif
    if (!pio_sm_is_tx_fifo_full(led_pio, led_sm))
        pio_sm_put(led_pio, led_sm, w << 8u);
}

static void pio_load(void) {
    if (pio_loaded) return;
    led_offset = pio_add_program(led_pio, &ws2812_program);
    pio_loaded = true;
}

void led_init(void) {
    const uint8_t L = USBNIC_LED_LEVEL;
#if !USBNIC_LED_WS2812
#ifdef USBNIC_EXP_LED_OFF
    return;                                         /* experiment: the LED pin is never driven */
#endif
    gpio_init(USBNIC_LED_PIN);
    gpio_set_dir(USBNIC_LED_PIN, GPIO_OUT);
    led_put(L, 0, 0); sleep_ms(300);                /* one 300 ms flash: the LED works */
    led_put(0, 0, 0);
    return;
#else
    pio_load();
    led_sm = pio_claim_unused_sm(led_pio, true);
    ws2812_program_init(led_pio, led_sm, led_offset, PICO_DEFAULT_WS2812_PIN, 800000);
#endif
    led_put(L, 0, 0); sleep_ms(300);
    led_put(0, L, 0); sleep_ms(300);
    led_put(0, 0, L); sleep_ms(300);
    led_put(0, 0, 0);
}

void led_task(void) {
    const uint8_t L = USBNIC_LED_LEVEL;
    uint32_t now = to_ms_since_boot(get_absolute_time());
#if !USBNIC_LED_WS2812
    /* a plain LED: blink 1 Hz = not mounted; a short flash every second =
     * no lease; on = lease (an app's colour: on, black: off); off
     * briefly = HTTP traffic */
    bool on;
    if (override_on && tud_mounted() && g_stats.lease_active)
        on = override_rgb[0] || override_rgb[1] || override_rgb[2];
    else if (!tud_mounted()) on = (now / 500) & 1;
    else if (!g_stats.lease_active) on = now % 1000 < 100;
    else if (now - g_stats.last_http_ms < 150) on = (now / 40) & 1;
    else on = true;
    led_put(on ? L : 0, 0, 0);
    return;
#endif

    /* an app's colour (port_status_led_override) is shown only while the
     * link is fine: "not mounted" and "no lease" always win, so a dead
     * link stays visible whatever the app does */
    if (override_on && tud_mounted() && g_stats.lease_active) {
        led_put(override_rgb[0], override_rgb[1], override_rgb[2]);
    } else if (!tud_mounted()) {
        if ((now / 500) & 1) led_put(L, 0, 0); else led_put(0, 0, 0);
    } else if (!g_stats.lease_active) {
        led_put(L, L / 2, 0);
    } else if (now - g_stats.last_http_ms < 150) {
        if ((now / 40) & 1) led_put(0, 0, L); else led_put(0, L / 3, 0);
    } else {
        led_put(0, L, 0);
    }
}

/* ---- port API: status LED override, WS2812 strip (PIO + DMA) ---- */

void port_status_led_override(bool on, uint8_t r, uint8_t g, uint8_t b) {
    override_on = on;
    override_rgb[0] = r; override_rgb[1] = g; override_rgb[2] = b;
    led_task();                          /* show it now */
}

#define STRIP_MAX 256
static uint32_t *strip_buf;              /* malloc'd at init: only apps with a strip pay */
static unsigned strip_max;
static int strip_dma = -1;

bool port_ws2812_strip_init(unsigned pin, unsigned max_leds) {
    if (strip_dma >= 0 || max_leds == 0 || max_leds > STRIP_MAX) return false;
    pio_load();
    strip_buf = malloc(max_leds * sizeof *strip_buf);
    if (!strip_buf) return false;
    int sm = pio_claim_unused_sm(led_pio, false);
    int ch = dma_claim_unused_channel(false);
    if (sm < 0 || ch < 0) {
        if (sm >= 0) pio_sm_unclaim(led_pio, (uint)sm);
        if (ch >= 0) dma_channel_unclaim((uint)ch);
        free(strip_buf);
        strip_buf = NULL;
        return false;
    }
    ws2812_program_init(led_pio, (uint)sm, led_offset, pin, 800000);
    dma_channel_config c = dma_channel_get_default_config((uint)ch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(led_pio, (uint)sm, true));
    dma_channel_configure((uint)ch, &c, &led_pio->txf[sm], strip_buf, 0, false);
    strip_dma = ch;
    strip_max = max_leds;
    return true;
}

/* a frame is latched by >= 50 us of low after the last bit; the next DMA
 * start comes at least one main-loop pass later, and writes are paced by
 * the app (20 ms), so no extra reset gap is needed */
bool port_ws2812_strip_busy(void) {
    return strip_dma >= 0 && dma_channel_is_busy((uint)strip_dma);
}

bool port_ws2812_strip_write(const uint8_t *rgb, unsigned n) {
    if (strip_dma < 0 || n > strip_max || port_ws2812_strip_busy()) return false;
    for (unsigned i = 0; i < n; i++) {
        uint32_t r = rgb[3 * i], g = rgb[3 * i + 1], b = rgb[3 * i + 2];
        strip_buf[i] = ((g << 16) | (r << 8) | b) << 8;   /* GRB, as almost all strips */
    }
    dma_channel_transfer_from_buffer_now((uint)strip_dma, strip_buf, n);
    return true;
}
