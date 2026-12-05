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

/* Phase 1 keeps the prototype's fixed 192.168.7.1/24; the UID-derived /30
 * (plan section 7.2) is the #else branch in net_services.c. */
#define PROBE_FIXED_IP       1

/* Identity derived from the flash unique ID (filled by probe_ids_init). */
typedef struct {
    uint8_t  uid[8];
    char     uid_str[17];
    char     hostname[16];               /* <prefix>-xxxx */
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
