/* SPDX-License-Identifier: Apache-2.0 */
/* rp2 port: the second core (usbnic/port.h), linked for apps with
 * USBNIC_APP_PORT_FEATURES CORE1. */
#include "usbnic/port.h"

#include "pico/multicore.h"

extern volatile bool g_port_core1_on;   /* port.c: flash writes refuse while set */
#define core1_on g_port_core1_on

bool port_core1_start(void (*fn)(void)) {
    if (core1_on || !fn) return false;
    core1_on = true;
    multicore_launch_core1(fn);
    return true;
}

void port_core1_stop(void) {
    if (!core1_on) return;
    multicore_reset_core1();
    core1_on = false;
}

bool port_core1_running(void) { return core1_on; }
