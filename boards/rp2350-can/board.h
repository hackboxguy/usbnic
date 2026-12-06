/* SPDX-License-Identifier: Apache-2.0 */
/* RP2350 CAN board. The SDK board is pico2 (RP2350A, 4 MB flash); the
 * pins below are this board's. */
#ifndef USBNIC_BOARD_H
#define USBNIC_BOARD_H

#define USBNIC_LED_WS2812     0
#define USBNIC_LED_PIN        25     /* plain red LED, active high */

/* CAN controller: MCP2515-compatible (XL2515) */
#define USBNIC_CAN_SPI        1      /* SPI1 */
#define USBNIC_CAN_SCK        10
#define USBNIC_CAN_MOSI       11
#define USBNIC_CAN_MISO       12
#define USBNIC_CAN_CS         9
#define USBNIC_CAN_INT        8      /* active low */
#define USBNIC_CAN_OSC_HZ     16000000u
/* no reset pin (reset by the SPI RESET command), CLKOUT and RXnBF not
 * connected; the transceiver's Rs is tied to GND through 1 kOhm (always
 * high speed, no standby control); the termination is a DIP switch the
 * firmware cannot read. */

#endif
