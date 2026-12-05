/* SPDX-License-Identifier: Apache-2.0 */
/* nologo RP2350 USB stick. Pins come from the pico-sdk board header
 * (nologo_rp2350_usb.h); only usbnic-specific additions go here. */
#ifndef USBNIC_BOARD_H
#define USBNIC_BOARD_H
#define USBNIC_LED_WS2812   1      /* status LED is a WS2812 on PICO_DEFAULT_WS2812_PIN (22) */
#define USBNIC_LED_ORDER_RGB 0     /* GRB */
#endif
