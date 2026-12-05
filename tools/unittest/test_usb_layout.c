/* SPDX-License-Identifier: Apache-2.0 */
/* core/usb/usb_layout.c + ncm_function.c: configuration descriptor builder.
 * The network-only layout must stay byte-identical to the released device
 * (5378050, read from the device with a USB descriptor dump). */
#include <stdlib.h>
#include <string.h>

#include "ncm_function.h"
#include "usb_layout.h"
#include "utest.h"

/* configuration descriptor of probe/wsled at 5378050 (identical on both boards) */
static const uint8_t golden_cfg[94] = {
    0x09, 0x02, 0x5e, 0x00, 0x02, 0x01, 0x00, 0x80, 0x32, 0x08, 0x0b, 0x00, 0x02, 0x02, 0x0d, 0x00,
    0x00, 0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x0d, 0x00, 0x04, 0x05, 0x24, 0x00, 0x10, 0x01, 0x05,
    0x24, 0x06, 0x00, 0x01, 0x0d, 0x24, 0x0f, 0x05, 0x00, 0x00, 0x00, 0x00, 0xea, 0x05, 0x00, 0x00,
    0x00, 0x06, 0x24, 0x1a, 0x00, 0x01, 0x00, 0x07, 0x05, 0x81, 0x03, 0x40, 0x00, 0x32, 0x09, 0x04,
    0x01, 0x00, 0x00, 0x0a, 0x00, 0x01, 0x00, 0x09, 0x04, 0x01, 0x01, 0x02, 0x0a, 0x00, 0x01, 0x00,
    0x07, 0x05, 0x82, 0x02, 0x40, 0x00, 0x00, 0x07, 0x05, 0x02, 0x02, 0x40, 0x00, 0x00};

/* a vendor-HID-like function: 1 interface, IN + OUT on one endpoint number */
static uint16_t hid_desc(uint8_t *out, uint16_t max, const usbnic_usb_alloc_t *a) {
    const uint8_t d[] = {
        9, 0x04, a->first_itf, 0, 2, 0x03, 0, 0, a->first_str,          /* interface, HID */
        9, 0x21, 0x11, 0x01, 0, 1, 0x22, 34, 0,                          /* HID 1.11, report 34 B */
        7, 0x05, (uint8_t)(0x80 | a->ep[0]), 0x03, 64, 0, 1,            /* interrupt IN */
        7, 0x05, a->ep[0], 0x03, 64, 0, 1};                             /* interrupt OUT */
    if (max < sizeof d) return 0;
    memcpy(out, d, sizeof d);
    return sizeof d;
}
static const char *const hid_strings[] = {"tapster control"};
static const usbnic_usb_function_t hid_fn = {
    .name = "tapster-hid", .itf_count = 1, .ep_count = 1, .str_count = 1, .strings = hid_strings,
    .desc = hid_desc};
static const usbnic_usb_function_t other_fn = {
    .name = "other", .itf_count = 1, .ep_count = 1, .desc = hid_desc};
static const usbnic_usb_function_t greedy_fn = {        /* more than USBNIC_USB_MAX_EP_NUMS */
    .name = "greedy", .itf_count = 1, .ep_count = USBNIC_USB_MAX_EP_NUMS + 1, .desc = hid_desc};
static const usbnic_usb_function_t full_fn = {
    .name = "full", .itf_count = 1, .ep_count = USBNIC_USB_MAX_EP_NUMS, .desc = hid_desc};
static const usbnic_usb_function_t no_desc_fn = {.name = "x", .itf_count = 1};

int main(void) {
    uint8_t cfg[256];
    usb_layout_t l;
    const usbnic_usb_function_t *ncm_only[] = {&usbnic_ncm_function};

    /* network only: byte-identical, PID 0x4001 */
    CHECK_EQ_INT(usb_layout_build(ncm_only, 1, cfg, sizeof cfg, &l), USB_LAYOUT_OK);
    CHECK_EQ_INT(l.cfg_len, sizeof golden_cfg);
    CHECK(memcmp(cfg, golden_cfg, sizeof golden_cfg) == 0);
    CHECK_EQ_INT(l.pid, 0x4001);
    CHECK_EQ_INT(l.bcd_device, 0x0100);
    CHECK_EQ_INT(l.max_power_ma, 100);
    CHECK_EQ_STR(l.layout, "ncm");
    CHECK_EQ_INT(l.itf_total, 2);
    CHECK_EQ_INT(l.str_total, USB_LAYOUT_CORE_STRINGS);
    CHECK(usb_layout_string(&l, USB_LAYOUT_CORE_STRINGS) == NULL);

    /* network + tapster HID: numbered after the network function */
    const usbnic_usb_function_t *with_hid[] = {&usbnic_ncm_function, &hid_fn};
    CHECK_EQ_INT(usb_layout_build(with_hid, 2, cfg, sizeof cfg, &l), USB_LAYOUT_OK);
    CHECK_EQ_STR(l.layout, "ncm+tapster-hid");
    CHECK_EQ_INT(l.pid, 0x4002);
    CHECK_EQ_INT(l.max_power_ma, 250);
    CHECK_EQ_INT(cfg[8], 125);                              /* bMaxPower, 2 mA units */
    CHECK_EQ_INT(l.cfg_len, 94 + 32);
    CHECK_EQ_INT(cfg[2] | cfg[3] << 8, 94 + 32);            /* wTotalLength */
    CHECK_EQ_INT(cfg[4], 3);                                /* bNumInterfaces */
    CHECK(memcmp(cfg + 9, golden_cfg + 9, sizeof golden_cfg - 9) == 0);   /* NCM part unchanged */
    const uint8_t *h = cfg + 94;
    CHECK_EQ_INT(h[2], 2);                                  /* interface 2 */
    CHECK_EQ_INT(h[8], USB_LAYOUT_CORE_STRINGS);            /* its string: index 6 */
    CHECK_EQ_INT(h[18 + 2], 0x83);                          /* endpoint number 3 */
    CHECK_EQ_INT(h[25 + 2], 0x03);
    CHECK_EQ_STR(usb_layout_string(&l, 6), "tapster control");
    CHECK(usb_layout_string(&l, 7) == NULL);
    CHECK(usb_layout_string(&l, 5) == NULL);                /* core strings are not the layout's */

    /* errors */
    const usbnic_usb_function_t *unknown[] = {&usbnic_ncm_function, &other_fn};
    CHECK_EQ_INT(usb_layout_build(unknown, 2, cfg, sizeof cfg, &l), USB_LAYOUT_UNKNOWN);
    const usbnic_usb_function_t *bad[] = {&usbnic_ncm_function, &no_desc_fn};
    CHECK_EQ_INT(usb_layout_build(bad, 2, cfg, sizeof cfg, &l), USB_LAYOUT_BAD_FUNCTION);
    const usbnic_usb_function_t *greedy[] = {&usbnic_ncm_function, &greedy_fn};
    CHECK_EQ_INT(usb_layout_build(greedy, 2, cfg, sizeof cfg, &l), USB_LAYOUT_BAD_FUNCTION);
    /* 2 + 3 x 4 = 14 endpoint numbers: the most the limits allow, still <= 15 */
    const usbnic_usb_function_t *most[] = {&usbnic_ncm_function, &full_fn, &full_fn, &full_fn};
    CHECK_EQ_INT(usb_layout_build(most, 4, cfg, sizeof cfg, &l), USB_LAYOUT_UNKNOWN);
    CHECK_EQ_INT(l.alloc[3].ep[3], 14);
    const usbnic_usb_function_t *five[] = {&usbnic_ncm_function, &hid_fn, &hid_fn, &hid_fn, &hid_fn};
    CHECK_EQ_INT(usb_layout_build(five, 5, cfg, sizeof cfg, &l), USB_LAYOUT_TOO_MANY_FUNCTIONS);
    CHECK_EQ_INT(usb_layout_build(five, 0, cfg, sizeof cfg, &l), USB_LAYOUT_TOO_MANY_FUNCTIONS);

    /* every buffer size: exact-size heap buffers, so ASan catches any write
     * past the end; only sizes >= the descriptor succeed */
    for (unsigned max = 0; max <= 140; max++) {
        uint8_t *b = malloc(max ? max : 1);
        usb_layout_err_t e = usb_layout_build(with_hid, 2, b, (uint16_t)max, &l);
        CHECK(max >= 126 ? e == USB_LAYOUT_OK : e == USB_LAYOUT_NO_ROOM);
        free(b);
    }
    UTEST_MAIN_END();
}
