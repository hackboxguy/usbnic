/* SPDX-License-Identifier: Apache-2.0 */
#include "usbtrace.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "usbnic/port.h"
#include "usbnic/usb.h"
#include "device/dcd.h"

#include "blackbox.h"
#include "logring.h"

typedef struct {
    uint32_t t_ms;
    uint8_t  kind;      /* dcd event id, or 0xEE = stall */
    uint8_t  b[8];
    uint32_t x;
} tr_ent_t;

#define TR_N 64
static tr_ent_t tr[TR_N];
static volatile uint32_t tr_w, tr_r, tr_lost;
volatile uint32_t g_usb_stalls;
volatile uint32_t g_last_setup_ms;
static uint8_t last_setup[8];

static void tr_put(uint8_t kind, const uint8_t *b, uint32_t x) {
    uint32_t irq = port_irq_save();
    if (tr_w - tr_r < TR_N) {
        tr_ent_t *e = &tr[tr_w % TR_N];
        e->t_ms = port_time_ms();
        e->kind = kind;
        if (b) memcpy(e->b, b, 8); else memset(e->b, 0, 8);
        e->x = x;
        tr_w++;
    } else {
        tr_lost++;
    }
    port_irq_restore(irq);
}

void __real_dcd_event_handler(dcd_event_t const *event, bool in_isr);
/* Interrupt time of the last completed IN transfer per endpoint number
 * (usbnic/usb.h usbnic_usb_in_done_us). Written in the ISR; the reader is the
 * class's transfer-complete callback, before it queues the next transfer. */
static volatile uint64_t in_done_us[16];

uint64_t usbnic_usb_in_done_us(uint8_t ep_addr) { return in_done_us[ep_addr & 0x0F]; }

void USBNIC_RAMFUNC(__wrap_dcd_event_handler)(dcd_event_t const *event, bool in_isr) {
    if (event->event_id == DCD_EVENT_XFER_COMPLETE && (event->xfer_complete.ep_addr & 0x80))
        in_done_us[event->xfer_complete.ep_addr & 0x0F] = port_time_us64();
    switch (event->event_id) {
    case DCD_EVENT_SETUP_RECEIVED:
        memcpy(last_setup, &event->setup_received, 8);
        g_last_setup_ms = port_time_ms();
        tr_put(DCD_EVENT_SETUP_RECEIVED, last_setup, 0);
        break;
    case DCD_EVENT_BUS_RESET:
    case DCD_EVENT_UNPLUGGED:
    case DCD_EVENT_SUSPEND:
    case DCD_EVENT_RESUME:
        tr_put(event->event_id, NULL, 0);
        break;
    case DCD_EVENT_XFER_COMPLETE:
        if (event->xfer_complete.result != XFER_RESULT_SUCCESS) {
            uint8_t b[8] = {event->xfer_complete.ep_addr, event->xfer_complete.result};
            tr_put(DCD_EVENT_XFER_COMPLETE, b, event->xfer_complete.len);
        }
        break;
    default:
        break;
    }
    __real_dcd_event_handler(event, in_isr);
}

void __real_dcd_edpt_stall(uint8_t rhport, uint8_t ep_addr);
void __wrap_dcd_edpt_stall(uint8_t rhport, uint8_t ep_addr) {
    g_usb_stalls++;
    /* for EP0 the interesting part is which request got stalled */
    tr_put(0xEE, (ep_addr & 0x7F) == 0 ? last_setup : NULL, ep_addr);
    __real_dcd_edpt_stall(rhport, ep_addr);
}

static const char *std_req_name(uint8_t r) {
    static const char *n[] = {"GET_STATUS", "CLEAR_FEATURE", "?", "SET_FEATURE", "?",
                              "SET_ADDRESS", "GET_DESCRIPTOR", "SET_DESCRIPTOR",
                              "GET_CONFIGURATION", "SET_CONFIGURATION", "GET_INTERFACE",
                              "SET_INTERFACE", "SYNCH_FRAME"};
    return r < sizeof n / sizeof n[0] ? n[r] : "?";
}

static void fmt_setup(char *out, size_t n, const uint8_t *s) {
    uint8_t type = (s[0] >> 5) & 3;
    const char *rcpt[] = {"dev", "itf", "ep", "oth"};
    const char *tn[] = {"std", "class", "vendor", "rsvd"};
    uint16_t wValue = (uint16_t)(s[2] | s[3] << 8), wIndex = (uint16_t)(s[4] | s[5] << 8),
             wLength = (uint16_t)(s[6] | s[7] << 8);
    snprintf(out, n, "%02x %02x %04x %04x %04x %s %s %s %s", s[0], s[1], wValue, wIndex,
             wLength, (s[0] & 0x80) ? "IN " : "OUT", tn[type], rcpt[(s[0] & 0x1F) < 4 ? (s[0] & 0x1F) : 3],
             type == 0 ? std_req_name(s[1]) : "");
}

void usbtrace_task(void) {
    while (tr_r != tr_w) {
        tr_ent_t e = tr[tr_r % TR_N];
        tr_r++;
        char s[96];
        switch (e.kind) {
        case DCD_EVENT_SETUP_RECEIVED:
            fmt_setup(s, sizeof s, e.b);
            probe_log("usb: setup %s", s);
            break;
        case DCD_EVENT_BUS_RESET: probe_log("usb: BUS RESET"); break;
        case DCD_EVENT_UNPLUGGED: probe_log("usb: UNPLUGGED"); break;
        case DCD_EVENT_SUSPEND:   probe_log("usb: SUSPEND"); blackbox_trigger(500); break;
        case DCD_EVENT_RESUME:    probe_log("usb: RESUME"); break;
        case DCD_EVENT_XFER_COMPLETE:
            probe_log("usb: XFER FAILED ep 0x%02x result %u len %lu", e.b[0], e.b[1],
                      (unsigned long)e.x);
            blackbox_trigger(1500);
            break;
        case 0xEE:
            /* GET_DESCRIPTOR stalls (device qualifier etc.) are normal */
            if (!((e.x & 0x7F) == 0 && e.b[1] == 0x06)) blackbox_trigger(1500);
            if ((e.x & 0x7F) == 0) {
                fmt_setup(s, sizeof s, e.b);
                probe_log("usb: STALL ep0 for setup %s", s);
            } else {
                probe_log("usb: STALL ep 0x%02lx", (unsigned long)e.x);
            }
            break;
        }
    }
    if (tr_lost) {
        probe_log("usb: trace overflow, %lu events lost", (unsigned long)tr_lost);
        tr_lost = 0;
    }
}
