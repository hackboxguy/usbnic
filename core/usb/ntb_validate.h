/* SPDX-License-Identifier: MIT */
/* NTB16 structure check, extracted from TinyUSB's ncm_device.c (MIT, see
 * ntb_validate.c). Pure logic: shared by the firmware and the unit tests. */
#ifndef NTB_VALIDATE_H
#define NTB_VALIDATE_H

#include <stdbool.h>
#include <stdint.h>

/* true if ntb[0..len) is an NTB16 whose first NDP16 and every datagram it
 * lists lie inside len bytes, the list is 0/0-terminated within the NDP,
 * and wBlockLength <= max_block. wNextNdpIndex != 0 is not supported. */
bool ncm_ntb_validate(const uint8_t *ntb, uint32_t len, uint32_t max_block);

#endif
