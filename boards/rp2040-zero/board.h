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
#endif
