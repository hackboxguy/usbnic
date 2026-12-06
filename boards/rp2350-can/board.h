/* SPDX-License-Identifier: Apache-2.0 */
/* RP2350 CAN board. The SDK board is pico2 (RP2350A, 4 MB flash); the
 * pins below are this board's. Each can be overridden for a bring-up
 * build: make exp APP=can BOARD=rp2350-can EXP_TAG=int7 EXP_DEFS="USBNIC_CAN_INT=7". */
#ifndef USBNIC_BOARD_H
#define USBNIC_BOARD_H

#ifndef USBNIC_LED_WS2812
#define USBNIC_LED_WS2812     0
#endif
#ifndef USBNIC_LED_PIN
#define USBNIC_LED_PIN        25     /* plain green LED (Led1, 470 ohm to GND), active high */
#endif

/* The buck-boost's MODE pin (100k to GND: power-save mode at light load).
 * Driven high (PWM mode) first thing in main(). Observed on one board:
 * in power-save mode it lost its 3V3 every 10-80 s when idle under our
 * firmware (a power-on reset, off for about 17 s, VSYS steady up to the
 * drop); with the pin high, no drop (docs/can-bringup.md). The boot ROM,
 * which leaves it low, was stable. */
#ifndef USBNIC_BOARD_SMPS_MODE_PIN
#define USBNIC_BOARD_SMPS_MODE_PIN 23
#endif

/* CAN controller: MCP2515-compatible (XL2515) */
#ifndef USBNIC_CAN_SPI
#define USBNIC_CAN_SPI        1      /* SPI1 */
#endif
#ifndef USBNIC_CAN_SCK
#define USBNIC_CAN_SCK        10
#endif
#ifndef USBNIC_CAN_MOSI
#define USBNIC_CAN_MOSI       11
#endif
#ifndef USBNIC_CAN_MISO
#define USBNIC_CAN_MISO       12
#endif
#ifndef USBNIC_CAN_CS
#define USBNIC_CAN_CS         9
#endif
#ifndef USBNIC_CAN_INT
#define USBNIC_CAN_INT        8      /* active low */
#endif
#ifndef USBNIC_CAN_OSC_HZ
#define USBNIC_CAN_OSC_HZ     16000000u
#endif
/* no reset pin (reset by the SPI RESET command), CLKOUT and RXnBF not
 * connected; the transceiver's Rs is tied to GND through 1 kOhm (always
 * high speed, no standby control); the termination is a DIP switch the
 * firmware cannot read. */

#endif
