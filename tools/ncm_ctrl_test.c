/* SPDX-License-Identifier: Apache-2.0 */
/* Send the NCM class requests Windows UsbNcm.sys may issue and print the
 * device's answers. Temporarily detaches cdc_ncm (needs root).
 *   cc -o ncm_ctrl_test ncm_ctrl_test.c -lusb-1.0 && sudo ./ncm_ctrl_test */
#include <libusb-1.0/libusb.h>
#include <stdio.h>
#include <string.h>

#define OUT_CLASS_ITF (LIBUSB_REQUEST_TYPE_CLASS | LIBUSB_RECIPIENT_INTERFACE | LIBUSB_ENDPOINT_OUT)
#define IN_CLASS_ITF  (LIBUSB_REQUEST_TYPE_CLASS | LIBUSB_RECIPIENT_INTERFACE | LIBUSB_ENDPOINT_IN)

static libusb_device_handle *h;

static void req(const char *name, uint8_t type, uint8_t r, uint16_t val, uint8_t *buf, uint16_t len) {
    int n = libusb_control_transfer(h, type, r, val, 0, buf, len, 1000);
    printf("%-28s 0x%02x -> ", name, r);
    if (n < 0) { printf("%s\n", libusb_error_name(n)); return; }
    printf("ok (%d B)", n);
    if (type & LIBUSB_ENDPOINT_IN) { printf(":"); for (int i = 0; i < n; i++) printf(" %02x", buf[i]); }
    printf("\n");
}

int main(void) {
    libusb_init(NULL);
    h = libusb_open_device_with_vid_pid(NULL, 0xCAFE, 0x4001);
    if (!h) { fprintf(stderr, "probe CAFE:4001 not found\n"); return 1; }
    int detached = 0;
    if (libusb_kernel_driver_active(h, 0) == 1) { libusb_detach_kernel_driver(h, 0); detached = 1; }
    if (libusb_claim_interface(h, 0)) { fprintf(stderr, "claim failed\n"); return 1; }

    uint8_t b[64];
    req("GetNtbParameters", IN_CLASS_ITF, 0x80, 0, b, 28);
    req("GetNtbFormat", IN_CLASS_ITF, 0x83, 0, b, 2);
    req("SetNtbFormat(16)", OUT_CLASS_ITF, 0x84, 0, NULL, 0);
    req("SetNtbFormat(32) expect STALL", OUT_CLASS_ITF, 0x84, 1, NULL, 0);
    req("GetNtbInputSize", IN_CLASS_ITF, 0x85, 0, b, 4);
    uint8_t in8[8] = {0x00, 0x0c, 0, 0, 8, 0, 0, 0};       /* 3072, 8 datagrams */
    req("SetNtbInputSize(3072, 8 B)", OUT_CLASS_ITF, 0x86, 0, in8, 8);
    req("GetNtbInputSize", IN_CLASS_ITF, 0x85, 0, b, 4);
    uint8_t in4[4] = {0x80, 0x0c, 0, 0};                   /* 3200 */
    req("SetNtbInputSize(3200, 4 B)", OUT_CLASS_ITF, 0x86, 0, in4, 4);
    req("SetEthPacketFilter(0x0f)", OUT_CLASS_ITF, 0x43, 0x000f, NULL, 0);
    uint8_t mc[12] = {0x01, 0x00, 0x5e, 0, 0, 0xfb, 0x33, 0x33, 0, 0, 0, 1};
    req("SetEthMulticastFilters(2)", OUT_CLASS_ITF, 0x40, 2, mc, 12);
    req("GetNetAddress", IN_CLASS_ITF, 0x81, 0, b, 6);
    req("GetMaxDatagramSize", IN_CLASS_ITF, 0x87, 0, b, 2);
    uint8_t mds[2] = {0xea, 0x05};
    req("SetMaxDatagramSize(1514)", OUT_CLASS_ITF, 0x88, 0, mds, 2);
    req("GetCrcMode", IN_CLASS_ITF, 0x89, 0, b, 2);
    req("SetCrcMode(0)", OUT_CLASS_ITF, 0x8a, 0, NULL, 0);
    req("GetEthStatistic expect STALL", IN_CLASS_ITF, 0x44, 1, b, 4);

    libusb_release_interface(h, 0);
    if (detached) libusb_attach_kernel_driver(h, 0);
    libusb_close(h);
    libusb_exit(NULL);
    return 0;
}
