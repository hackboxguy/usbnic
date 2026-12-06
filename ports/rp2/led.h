/* SPDX-License-Identifier: Apache-2.0 */
#ifndef LED_H
#define LED_H
/* Status LED. A WS2812 (USBNIC_LED_WS2812, pin from the board header):
 *   red blink 1 Hz   = USB not mounted
 *   yellow solid     = mounted, no DHCP lease given yet
 *   green solid      = lease given
 *   blue flicker     = HTTP traffic in the last ~150 ms
 * At boot: red, green, blue for 300 ms each (colour-order self-test).
 * An app may show its own colour instead (port_status_led_override, e.g.
 * wsled's pixel 0), but only while the host holds its lease: red blink and
 * yellow still show a missing link. The blue HTTP flicker is not shown
 * while an app owns the LED.
 * A plain LED (USBNIC_LED_PIN in board.h): blink 1 Hz = not mounted, a
 * 100 ms flash every second = no lease, on = lease, flicker = HTTP traffic;
 * one 300 ms flash at boot. An app's colour shows as on (black: off). */
void led_init(void);
void led_task(void);
#endif
