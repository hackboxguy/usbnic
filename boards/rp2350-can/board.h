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
#define USBNIC_LED_PIN        25     /* plain red LED, active high */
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
