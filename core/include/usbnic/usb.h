/* SPDX-License-Identifier: Apache-2.0 */
/* USB functions an app adds next to the network function (plan section 8,
 * phase 2b step 1).
 *
 * The device is always: one configuration, the CDC-NCM network function
 * first (interfaces 0-1, endpoints 1-2, the MS OS 2.0 WINNCM subset stays on
 * it), then the app's functions in the order listed in usbnic_app_t
 * .usb_functions. The core numbers interfaces, endpoints and strings, builds
 * the configuration descriptor and picks the product ID from the layout
 * (the function names joined with "+", core/usb/usb_layout.c). An app with
 * no extra functions keeps the plain NCM layout and its descriptors.
 *
 * A function describes itself with desc(): it writes its interface (and
 * IAD, class, endpoint) descriptors using the numbers in the allocation.
 * Its class requests and transfers are handled by `driver`, a TinyUSB
 * application class driver (usbd_class_driver_t), or by a TinyUSB built-in
 * class the app enables in its tusb configuration (driver NULL).
 */
#ifndef USBNIC_USB_H
#define USBNIC_USB_H

#include <stdint.h>

#define USBNIC_USB_MAX_FUNCTIONS 4      /* network function included */
#define USBNIC_USB_MAX_EP_NUMS   4      /* endpoint numbers per function */

typedef struct {
    uint8_t first_itf;                  /* number of the function's first interface */
    uint8_t ep[USBNIC_USB_MAX_EP_NUMS]; /* endpoint numbers 1..15 (OR 0x80 for IN) */
    uint8_t first_str;                  /* string index of the function's strings[0] */
} usbnic_usb_alloc_t;

typedef struct usbnic_usb_function {
    const char *name;                   /* layout tag, e.g. "tapster-hid": [a-z0-9-] */
    uint8_t itf_count;                  /* interfaces it uses */
    uint8_t ep_count;                   /* endpoint numbers it needs (IN and OUT may share one) */
    uint8_t str_count;
    const char *const *strings;         /* str_count ASCII strings, e.g. the interface name */
    /* Write the function's descriptors to out (at most max bytes); return
     * the length, or 0 if it does not fit. Called once at boot, before USB
     * starts; must not depend on anything set later. */
    uint16_t (*desc)(uint8_t *out, uint16_t max, const usbnic_usb_alloc_t *a);
    const void *driver;                 /* const usbd_class_driver_t *, or NULL */
} usbnic_usb_function_t;

/* Time (port_time_us64) at which the USB interrupt reported the last IN
 * transfer on endpoint ep_addr complete: for timestamps that must not
 * depend on main-loop latency (tapster TIME_TX). Read it from the class's
 * transfer-complete callback. 0 if none yet. */
uint64_t usbnic_usb_in_done_us(uint8_t ep_addr);

#endif /* USBNIC_USB_H */
