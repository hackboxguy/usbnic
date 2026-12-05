/* SPDX-License-Identifier: Apache-2.0 */
#include "usb_layout.h"

#include <string.h>

/* Per descriptor layout (plan 7.1), shared by every app with that layout:
 * the PID (test VID 0xCAFE until pid.codes grants IDs), bcdDevice and the
 * bus power the configuration asks for. bcdDevice is NOT the firmware
 * version: Windows sets a device up again (~30 s on the first plug) when it
 * changes, so it changes only with the USB function set of the layout. */
static const usb_layout_info_t layouts[] = {
    {"ncm", 0x4001, 0x0100, 100},
    {"ncm+tapster-hid", 0x4002, 0x0100, 250},   /* the tip runs from the dongle's 5 V */
};

const usb_layout_info_t *usb_layout_info(const char *layout) {
    for (unsigned i = 0; i < sizeof layouts / sizeof layouts[0]; i++)
        if (strcmp(layout, layouts[i].layout) == 0) return &layouts[i];
    return 0;
}

const char *usb_layout_err_str(usb_layout_err_t e) {
    switch (e) {
    case USB_LAYOUT_OK: return "ok";
    case USB_LAYOUT_TOO_MANY_FUNCTIONS: return "too many functions";
    case USB_LAYOUT_TOO_MANY_ENDPOINTS: return "too many endpoints";
    case USB_LAYOUT_BAD_FUNCTION: return "bad function";
    case USB_LAYOUT_NO_ROOM: return "descriptor too long";
    case USB_LAYOUT_UNKNOWN: return "no product ID for this layout";
    }
    return "?";
}

usb_layout_err_t usb_layout_build(const usbnic_usb_function_t *const *fns, unsigned n,
                                  uint8_t *cfg, uint16_t cfg_max, usb_layout_t *out) {
    memset(out, 0, sizeof *out);
    if (n == 0 || n > USBNIC_USB_MAX_FUNCTIONS) return USB_LAYOUT_TOO_MANY_FUNCTIONS;
    if (cfg_max < 9) return USB_LAYOUT_NO_ROOM;
    uint16_t len = 9;                                   /* configuration header, filled last */
    unsigned ep_next = 1, itf_next = 0, str_next = USB_LAYOUT_CORE_STRINGS;
    size_t lay = 0;
    for (unsigned i = 0; i < n; i++) {
        const usbnic_usb_function_t *f = fns[i];
        if (!f || !f->desc || !f->name || f->itf_count == 0 || f->ep_count > USBNIC_USB_MAX_EP_NUMS ||
            (f->str_count && !f->strings))
            return USB_LAYOUT_BAD_FUNCTION;
        if (ep_next + f->ep_count - 1 > USB_LAYOUT_MAX_EP_NUM) return USB_LAYOUT_TOO_MANY_ENDPOINTS;
        if (itf_next + f->itf_count > 255 || str_next + f->str_count > 255) return USB_LAYOUT_BAD_FUNCTION;
        usbnic_usb_alloc_t *a = &out->alloc[i];
        a->first_itf = (uint8_t)itf_next;
        for (unsigned k = 0; k < f->ep_count; k++) a->ep[k] = (uint8_t)(ep_next + k);
        a->first_str = (uint8_t)(f->str_count ? str_next : 0);
        uint16_t w = f->desc(cfg + len, (uint16_t)(cfg_max - len), a);
        if (w == 0 || w > cfg_max - len) return USB_LAYOUT_NO_ROOM;
        len = (uint16_t)(len + w);
        itf_next += f->itf_count;
        ep_next += f->ep_count;
        str_next += f->str_count;
        out->fn[i] = f;
        size_t nl = strlen(f->name);
        if (lay + nl + 2 > sizeof out->layout) return USB_LAYOUT_BAD_FUNCTION;
        if (i) out->layout[lay++] = '+';
        memcpy(out->layout + lay, f->name, nl);
        lay += nl;
        out->layout[lay] = 0;
    }
    out->n = n;
    out->itf_total = (uint8_t)itf_next;
    out->str_total = (uint8_t)str_next;
    out->cfg_len = len;
    const usb_layout_info_t *info = usb_layout_info(out->layout);
    out->pid = info ? info->pid : 0;
    out->bcd_device = info ? info->bcd_device : 0;
    out->max_power_ma = info ? info->max_power_ma : 100;
    const uint8_t hdr[9] = {9, 0x02, (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)itf_next, 1, 0, 0x80,
                            (uint8_t)(out->max_power_ma / 2)};
    memcpy(cfg, hdr, 9);
    return info ? USB_LAYOUT_OK : USB_LAYOUT_UNKNOWN;
}

const char *usb_layout_string(const usb_layout_t *l, unsigned i) {
    for (unsigned f = 0; f < l->n; f++) {
        const usbnic_usb_function_t *fn = l->fn[f];
        if (fn->str_count && i >= l->alloc[f].first_str && i < l->alloc[f].first_str + fn->str_count)
            return fn->strings[i - l->alloc[f].first_str];
    }
    return 0;
}
