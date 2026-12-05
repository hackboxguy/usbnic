/* SPDX-License-Identifier: MIT */
/*
 * Adapted from TinyUSB examples/device/net_lwip_webserver/src/usb_descriptors.c
 *
 * The MIT License (MIT)
 * Copyright (c) 2019 Ha Thach (tinyusb.org)
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#include <string.h>

#include "tusb.h"
#include "class/cdc/cdc.h"
#include "class/net/ncm.h"
#include "class/net/net_device.h"
#include "device/usbd_pvt.h"
#include "logring.h"
#include "ncm_function.h"
#include "usb_layout.h"
#include "usbnic/app.h"
#include "usbnic_config.h"
#include "usbnic_version.h"

/* MAC the host-side adapter uses (filled from the UID in probe_ids_init). */
uint8_t tud_network_mac_address[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};

enum { STRID_LANGID = 0, STRID_MANUFACTURER, STRID_PRODUCT, STRID_SERIAL,
       STRID_INTERFACE, STRID_MAC };

_Static_assert(STRID_INTERFACE == NCM_STRID_INTERFACE && STRID_MAC == NCM_STRID_MAC &&
               STRID_MAC + 1 == USB_LAYOUT_CORE_STRINGS, "core string indices");
_Static_assert(NCM_EP_SIZE == CFG_TUD_NET_ENDPOINT_SIZE && NCM_MAX_SEGMENT == CFG_TUD_NET_MTU,
               "NCM function parameters");

#define ITF_NUM_CDC 0                   /* the network function is always first */

/* ---- layout: the network function, then the app's (usbnic/usb.h) ---- */

static uint8_t cfg_desc[256];
static usb_layout_t layout;

void usbnic_usb_init(void) {
    const usbnic_usb_function_t *fns[USBNIC_USB_MAX_FUNCTIONS] = {&usbnic_ncm_function};
    unsigned n = 1;
    for (const usbnic_usb_function_t *const *f = usbnic_app.usb_functions; f && *f; f++) {
        if (n == USBNIC_USB_MAX_FUNCTIONS) { n++; break; }
        fns[n++] = *f;
    }
    usb_layout_err_t e = usb_layout_build(fns, n, cfg_desc, sizeof cfg_desc, &layout);
    if (e != USB_LAYOUT_OK) {
        /* never enumerate a half-built device: fall back to the network
         * function alone, so the page and the log still say why */
        LOG("usb: layout with the app's functions failed (%s): network function only",
            usb_layout_err_str(e));
        usb_layout_build(fns, 1, cfg_desc, sizeof cfg_desc, &layout);
    }
    LOG("usb: layout %s, PID %04x, %u interfaces, config %u bytes", layout.layout, layout.pid,
        layout.itf_total, layout.cfg_len);
}

const char *usbnic_usb_layout(void) { return layout.layout; }

/* TinyUSB application class drivers: the patched NCM driver, then each app
 * function's own driver (functions on a built-in TinyUSB class have none). */
extern const usbd_class_driver_t usbnic_ncm_class_driver;
static usbd_class_driver_t drivers[USBNIC_USB_MAX_FUNCTIONS];

usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *driver_count) {
    uint8_t k = 0;
    drivers[k++] = usbnic_ncm_class_driver;
    for (unsigned i = 1; i < layout.n; i++)
        if (layout.fn[i]->driver) drivers[k++] = *(const usbd_class_driver_t *)layout.fn[i]->driver;
    *driver_count = k;
    return drivers;
}

static tusb_desc_device_t desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0201,            /* 2.01: BOS for MS OS 2.0 */
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = USBNIC_USB_VID,
    .idProduct          = 0,                     /* from the layout */
    .bcdDevice          = 0,                   /* from the layout, not the version */
    .iManufacturer      = STRID_MANUFACTURER,
    .iProduct           = STRID_PRODUCT,
    .iSerialNumber      = STRID_SERIAL,
    .bNumConfigurations = 1,
};

uint8_t const *tud_descriptor_device_cb(void) {
    desc_device.idProduct = layout.pid;
    desc_device.bcdDevice = layout.bcd_device;
    return (uint8_t const *)&desc_device;
}

uint8_t g_usb_config_index_last;   /* last config descriptor index read */


uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    g_usb_config_index_last = index;
    return index == 0 ? cfg_desc : NULL;
}


/* ---- BOS + MS OS 2.0: compatible ID WINNCM so Windows 10 binds UsbNcm ---- */

#define BOS_TOTAL_LEN     (TUD_BOS_DESC_LEN + TUD_BOS_MICROSOFT_OS_DESC_LEN)
#define MS_OS_20_DESC_LEN 0x2E   /* set header + config subset + function subset + WINNCM */
#define VENDOR_REQ_MS_OS_20 1

static uint8_t const desc_bos[] = {
    TUD_BOS_DESCRIPTOR(BOS_TOTAL_LEN, 1),
    TUD_BOS_MS_OS_20_DESCRIPTOR(MS_OS_20_DESC_LEN, VENDOR_REQ_MS_OS_20),
};

uint8_t const *tud_descriptor_bos_cb(void) { return desc_bos; }

static uint8_t const desc_ms_os_20[] = {
    /* set header: length, type, windows version, total length */
    U16_TO_U8S_LE(0x000A), U16_TO_U8S_LE(MS_OS_20_SET_HEADER_DESCRIPTOR),
    U32_TO_U8S_LE(0x06030000), U16_TO_U8S_LE(MS_OS_20_DESC_LEN),
    /* configuration subset header */
    U16_TO_U8S_LE(0x0008), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_CONFIGURATION),
    0, 0, U16_TO_U8S_LE(MS_OS_20_DESC_LEN - 0x0A),
    /* function subset header */
    U16_TO_U8S_LE(0x0008), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_FUNCTION),
    ITF_NUM_CDC, 0, U16_TO_U8S_LE(MS_OS_20_DESC_LEN - 0x0A - 0x08),
    /* compatible ID WINNCM */
    U16_TO_U8S_LE(0x0014), U16_TO_U8S_LE(MS_OS_20_FEATURE_COMPATBLE_ID),
    'W', 'I', 'N', 'N', 'C', 'M', 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* no DeviceInterfaceGUIDs property: UsbNcm does not need one (the
     * prototype carried the TinyUSB example GUID; removed in phase 2) */
};
TU_VERIFY_STATIC(sizeof(desc_ms_os_20) == MS_OS_20_DESC_LEN, "Incorrect size");

bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage,
                                tusb_control_request_t const *request) {
    if (stage != CONTROL_STAGE_SETUP) return true;
    if (request->bmRequestType_bit.type == TUSB_REQ_TYPE_VENDOR &&
        request->bRequest == VENDOR_REQ_MS_OS_20 && request->wIndex == 7) {
        return tud_control_xfer(rhport, request, (void *)(uintptr_t)desc_ms_os_20,
                                MS_OS_20_DESC_LEN);
    }
    return false;
}


/* ---- strings ---- */

static uint16_t desc_str[40 + 1];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    static const char hex[] = "0123456789ABCDEF";
    unsigned n = 0;
    const char *s = NULL;

    switch (index) {
    case STRID_LANGID:
        desc_str[1] = 0x0409;
        n = 1;
        break;
    case STRID_MAC:
        for (unsigned i = 0; i < 6; i++) {
            desc_str[1 + n++] = hex[tud_network_mac_address[i] >> 4];
            desc_str[1 + n++] = hex[tud_network_mac_address[i] & 0xF];
        }
        break;
    case STRID_MANUFACTURER: s = USBNIC_MANUFACTURER; break;
    case STRID_PRODUCT:      s = USBNIC_PRODUCT; break;
    case STRID_SERIAL:       s = g_ids.uid_str; break;
    case STRID_INTERFACE:    s = USBNIC_INTERFACE_STR; break;
    default:
        s = usb_layout_string(&layout, index);    /* the app functions' strings */
        if (!s) return NULL;                      /* also 0xEE: no MS OS 1.0 */
        break;
    }
    if (s) {
        n = (unsigned)strlen(s);
        if (n > 40) n = 40;
        for (unsigned i = 0; i < n; i++) desc_str[1 + i] = (uint8_t)s[i];
    }
    desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
    return desc_str;
}
