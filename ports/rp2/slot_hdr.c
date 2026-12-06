/* SPDX-License-Identifier: Apache-2.0 */
/* RP2040: the slot header at the start of the image (linker override
 * ports/rp2/ld/section_boot2.incl). `link` is its own address, so the stage
 * and the updater can tell a slot-A link from a slot-B link. Built erased
 * where the buy writes (a trial image until bought). */
#include "stage/stage_logic.h"

__attribute__((section(".usbnic_slot_hdr"), used))
const stage_slot_hdr_t usbnic_slot_hdr = {
    .magic = STAGE_SLOT_MAGIC,
    .version = STAGE_SLOT_VERSION,
    .link = (uint32_t)(uintptr_t)&usbnic_slot_hdr,
    .bought = STAGE_NOT_BOUGHT,
    .bought_inv = STAGE_NOT_BOUGHT,
};
