/* SPDX-License-Identifier: Apache-2.0 */
/* Configuration descriptor builder (pure logic, unit-tested natively). */
#ifndef USB_LAYOUT_H
#define USB_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

#include "usbnic/usb.h"

/* Strings 0..USB_LAYOUT_CORE_STRINGS-1 belong to the core (language,
 * manufacturer, product, serial, NCM interface, MAC); function strings
 * follow in function order. */
#define USB_LAYOUT_CORE_STRINGS 6
#define USB_LAYOUT_MAX_EP_NUM   15

typedef struct {
    unsigned n;                                          /* functions */
    const usbnic_usb_function_t *fn[USBNIC_USB_MAX_FUNCTIONS];
    usbnic_usb_alloc_t alloc[USBNIC_USB_MAX_FUNCTIONS];
    uint8_t  itf_total, str_total;                       /* str_total: highest index + 1 */
    uint16_t cfg_len;
    uint16_t pid, bcd_device, max_power_ma;              /* from the layout table */
    char     layout[64];                                 /* "ncm+tapster-hid" */
} usb_layout_t;

typedef enum {
    USB_LAYOUT_OK = 0,
    USB_LAYOUT_TOO_MANY_FUNCTIONS,
    USB_LAYOUT_TOO_MANY_ENDPOINTS,
    USB_LAYOUT_BAD_FUNCTION,      /* missing desc(), 0 interfaces, too many endpoints/strings */
    USB_LAYOUT_NO_ROOM,           /* the descriptor does not fit in cfg */
    USB_LAYOUT_UNKNOWN,           /* no product ID for this combination of functions */
} usb_layout_err_t;

/* Build the configuration descriptor (configuration 1, bus powered, the
 * layout's max power) for fns[0..n-1] into cfg. fns[0] must be the network
 * function. On error, *out is partly filled and cfg must not be used. */
usb_layout_err_t usb_layout_build(const usbnic_usb_function_t *const *fns, unsigned n,
                                  uint8_t *cfg, uint16_t cfg_max, usb_layout_t *out);
const char *usb_layout_err_str(usb_layout_err_t e);

/* The function and string index for string descriptor index i (>= core strings). */
const char *usb_layout_string(const usb_layout_t *l, unsigned i);

/* Per-layout USB identity (test IDs until pid.codes; plan 7.1); NULL if unknown. */
typedef struct {
    const char *layout;
    uint16_t pid, bcd_device, max_power_ma;
} usb_layout_info_t;
const usb_layout_info_t *usb_layout_info(const char *layout);

#endif
