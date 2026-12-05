/* SPDX-License-Identifier: Apache-2.0 */
#ifndef USBTRACE_H
#define USBTRACE_H
/* Low-level USB trace: every SETUP packet, bus reset/suspend/resume, every
 * EP stall and failed transfer, captured in the ISR (via link-time wrapping
 * of dcd_event_handler / dcd_edpt_stall) and written to the log from the
 * main loop. */
#include <stdint.h>
void usbtrace_task(void);
extern volatile uint32_t g_usb_stalls;   /* EP0/EP stalls since boot */
extern volatile uint32_t g_last_setup_ms;
#endif
