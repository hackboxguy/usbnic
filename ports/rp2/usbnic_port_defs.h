/* SPDX-License-Identifier: Apache-2.0 */
/* rp2 definitions used by usbnic/port.h. */
#ifndef USBNIC_PORT_DEFS_H
#define USBNIC_PORT_DEFS_H
#include "pico.h"
/* Code on a tight interrupt path runs from RAM: an XIP cache miss costs
 * ~100 us on the first edge otherwise. */
#define USBNIC_RAMFUNC(name) __not_in_flash_func(name)
#endif
