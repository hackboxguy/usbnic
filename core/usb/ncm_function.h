/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NCM_FUNCTION_H
#define NCM_FUNCTION_H
#include "usbnic/usb.h"

#define NCM_STRID_INTERFACE 4       /* core strings (usb_layout.h) */
#define NCM_STRID_MAC       5
#define NCM_EP_SIZE         64      /* full speed bulk */
#define NCM_MAX_SEGMENT     1514    /* CFG_TUD_NET_MTU */

extern const usbnic_usb_function_t usbnic_ncm_function;
#endif
