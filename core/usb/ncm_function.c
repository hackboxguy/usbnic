/* SPDX-License-Identifier: Apache-2.0 */
/* The network function (CDC-NCM) as the first entry of the USB layout. Its
 * strings (interface name, MAC) are core strings 4 and 5. Kept free of
 * TinyUSB runtime calls so the unit test builds the exact firmware bytes. */
#include "ncm_function.h"

#include <string.h>

#include "tusb_option.h"
#include "class/cdc/cdc.h"
#include "class/net/ncm.h"
#include "class/net/net_device.h"   /* NCM_DATA_PROTOCOL_NETWORK_TRANSFER_BLOCK */
#include "device/usbd.h"

#define NCM_DESC_LEN TUD_CDC_NCM_DESC_LEN

static uint16_t ncm_desc(uint8_t *out, uint16_t max, const usbnic_usb_alloc_t *a) {
    if (max < NCM_DESC_LEN) return 0;
    const uint8_t d[] = {
        TUD_CDC_NCM_DESCRIPTOR(a->first_itf, NCM_STRID_INTERFACE, NCM_STRID_MAC,
                               (uint8_t)(0x80 | a->ep[0]), 64,       /* notification IN */
                               a->ep[1], (uint8_t)(0x80 | a->ep[1]),  /* data OUT, IN */
                               NCM_EP_SIZE, NCM_MAX_SEGMENT)};
    _Static_assert(sizeof d == NCM_DESC_LEN, "NCM descriptor length");
    memcpy(out, d, sizeof d);
    return (uint16_t)sizeof d;
}

const usbnic_usb_function_t usbnic_ncm_function = {
    .name = "ncm",
    .itf_count = 2,                 /* communication + data */
    .ep_count = 2,                  /* 1: notification, 2: data */
    .desc = ncm_desc,
    .driver = NULL,                 /* the patched NCM driver is always first (usb_descriptors.c) */
};
