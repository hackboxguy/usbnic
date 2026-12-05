/* SPDX-License-Identifier: Apache-2.0 */
/* probe app identity. Everything here is visible to the host. These are the
 * prototype's values, unchanged in phase 1; phase 2 replaces them together
 * with a Windows retest (plan section 7.1). */
#ifndef APP_CONFIG_H
#define APP_CONFIG_H

#define PROBE_VARIANT_STR     "NCM"

#define PROBE_USB_VID         0xCAFE      /* TinyUSB test VID: development only */
#define PROBE_USB_PID_NCM     0x4001

#define PROBE_MANUFACTURER    "hackboxguy-probe"
#define PROBE_PRODUCT         "USB-NIC Probe " PROBE_VARIANT_STR
#define PROBE_INTERFACE_STR   "USB-NIC Probe Network"

#define PROBE_HOSTNAME_PREFIX "fpga-probe"   /* -> fpga-probe-xxxx.local / .usb */
#define PROBE_DNS_ALIAS       "probe.usb"
#define PROBE_TOKEN_HEADER    "X-Probe-Token"  /* CSRF token header */

#define PROBE_LED_LEVEL       24             /* WS2812 brightness 0..255, keep it dim */

#endif
