/* SPDX-License-Identifier: Apache-2.0 */
/* Waveshare RP2040-Zero. Pins come from the pico-sdk board header
 * (waveshare_rp2040_zero.h); only usbnic-specific additions go here. */
#ifndef USBNIC_BOARD_H
#define USBNIC_BOARD_H
#define USBNIC_LED_WS2812   1      /* status LED is a WS2812 on PICO_DEFAULT_WS2812_PIN (16) */
#define USBNIC_LED_ORDER_RGB 0     /* GRB */
/* wsled: optional external WS2812 strip (GRB) on a spare pin, 3.3 V data;
 * most 5 V strips accept it over a short wire, else add a level shifter */
#define USBNIC_WSLED_STRIP_PIN 14
#define USBNIC_WSLED_STRIP_MAX 60
/* tapster (capability TAPSTER): tip 0 of the tapster project's rig. The tip
 * is a 5 V circuit and these pins are NOT 5 V tolerant: the wiring goes
 * through a BSS138 level converter (the tapster project's docs/spec.md 4.1).
 * ON and PLAY are open-drain button lines, never driven high. */
#define USBNIC_TAPSTER_PULSE    0   /* push-pull, high = touch */
#define USBNIC_TAPSTER_ON       5   /* button, active low */
#define USBNIC_TAPSTER_PLAY     10  /* button, active low */
#define USBNIC_TAPSTER_READBACK 29  /* input: the clicker MCU's pulse output */
#define USBNIC_TAPSTER_PROBE    15  /* push-pull, scope/loopback output */
#endif
