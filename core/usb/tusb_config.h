/* SPDX-License-Identifier: MIT */
/* Adapted from TinyUSB examples/device/net_lwip_webserver (MIT, (c) 2019 Ha Thach) */
#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

#include "lwipopts.h"

#ifndef BOARD_TUD_RHPORT
#define BOARD_TUD_RHPORT 0
#endif

#ifndef CFG_TUSB_MCU
#error CFG_TUSB_MCU must be defined
#endif

#define CFG_TUSB_OS          OPT_OS_PICO
#define CFG_TUSB_DEBUG       0
#define CFG_TUD_ENABLED      1
#define CFG_TUD_MAX_SPEED    OPT_MODE_FULL_SPEED
#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN   __attribute__((aligned(4)))
#define CFG_TUD_ENDPOINT0_SIZE 64

/* Our patched NCM driver (core/usb/ncm_device.c) is registered as an app
   driver; the SDK's copy stays compiled out. */
#define CFG_TUD_NCM          0
#define PROBE_OWN_NCM        1
#define CFG_TUD_ECM_RNDIS    0

/* NTB buffers sized for the largest profile (3200 B). Two of each so one
   NTB can be filled while the other is on the wire. */
#define CFG_TUD_NCM_IN_NTB_MAX_SIZE   3200
#define CFG_TUD_NCM_OUT_NTB_MAX_SIZE  3200
#define CFG_TUD_NCM_OUT_NTB_N         2
#define CFG_TUD_NCM_IN_NTB_N          2

/* TinyUSB built-in classes an app's USB functions use (usbnic/usb.h), e.g.
   CFG_TUD_HID: in the app's own app_tusb_config.h. */
#if __has_include("app_tusb_config.h")
#include "app_tusb_config.h"
#endif

#endif
