/* SPDX-License-Identifier: Apache-2.0 */
/* Core configuration and the device identity derived from the unique ID.
 * Per-app, host-visible identity (USB IDs, strings, names) comes from the
 * app's app_config.h. */
#ifndef USBNIC_CONFIG_H
#define USBNIC_CONFIG_H

#include <stdint.h>

#include "app_config.h"

#define PROBE_WATCHDOG_MS    2000
#define PROBE_DHCP_LEASE_S   (24 * 60 * 60)

/* ---- host-visible identity (plan 7.1, 7.2); an app may override any of
 * these in its app_config.h ---- */

/* Test VID until the pid.codes IDs are granted (owner decision 2026-12-05:
 * kept through phase 2 and its Windows retest). The PID follows from the
 * USB layout, one per descriptor layout shared by all apps
 * (core/usb/usb_layout.c: ncm 0x4001, ncm+tapster-hid 0x4002). */
#ifndef USBNIC_USB_VID
#define USBNIC_USB_VID        0xCAFE
#endif
#ifndef USBNIC_MANUFACTURER
#define USBNIC_MANUFACTURER   "usbnic"
#endif
#ifndef USBNIC_PRODUCT
#define USBNIC_PRODUCT        "usbnic " USBNIC_APP_NAME
#endif
#ifndef USBNIC_INTERFACE_STR
#define USBNIC_INTERFACE_STR  USBNIC_APP_NAME " network"   /* Windows shows "usbnic probe network" */
#endif
#ifndef USBNIC_HOSTNAME_PREFIX
#define USBNIC_HOSTNAME_PREFIX USBNIC_APP_NAME      /* probe -> probe-44ea.local / .usb */
#endif
#ifndef USBNIC_DNS_ALIAS
#define USBNIC_DNS_ALIAS      USBNIC_APP_NAME ".usb"
#endif
#define USBNIC_TOKEN_HEADER   "X-Usbnic-Token"     /* CSRF token header (all apps) */
#define PROBE_VARIANT_STR     "NCM"
#ifndef USBNIC_LED_LEVEL
#define USBNIC_LED_LEVEL      24                   /* WS2812 brightness 0..255, keep it dim */
#endif

/* Addressing: by default a /30 derived from the unique ID, so several
 * devices can share a PC: 10.<200 + uid[6] % 50>.<uid[7]>.1, host .2.
 * USBNIC_FIXED_IP=1 (make exp ... EXP_DEFS=USBNIC_FIXED_IP=1) gives the
 * prototype's 192.168.7.1/24, for the first bring-up of a new port. */
#ifndef USBNIC_FIXED_IP
#define USBNIC_FIXED_IP       0
#endif

/* Identity derived from the flash unique ID (filled by probe_ids_init). */
typedef struct {
    uint8_t  uid[8];
    char     uid_str[17];
    char     hostname[32];               /* <prefix>-xxxx */
    uint8_t  mac_host[6];                /* MAC the host's adapter uses */
    uint8_t  mac_dev[6];                 /* MAC of the lwIP netif */
    uint32_t ip_dev;                     /* network byte order */
    uint32_t ip_host;
    uint32_t netmask;
    char     ip_str[16];
    char     host_ip_str[16];
    uint32_t nonce;                      /* per-boot, for proxy detection */
    char     nonce_str[9];
    char     token[33];                  /* per-boot CSRF token (128 bit) */
    const char *reset_reason;
} probe_ids_t;

extern probe_ids_t g_ids;
void probe_ids_init(void);

#endif
