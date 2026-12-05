/* SPDX-License-Identifier: Apache-2.0 */
/* The .fw update file (docs/architecture.md, "Firmware update"): a 512-byte
 * header, then the payloads. Written by tools/fwtool.py (fw), read here.
 * All numbers little-endian.
 *
 *   0    8  magic "USBNICFW"
 *   8    4  format 1
 *  12    4  header size 512
 *  16    4  file size
 *  20    4  flags (0)
 *  24   16  chip     \
 *  40   32  board     | NUL-terminated text: who the file is for
 *  72   32  app       |
 * 104   48  version   |
 * 152   24  date     /
 * 176    4  boot KB  \ the flash layout the images expect (port layout:
 * 180    4  slot KB  /  region before the slots, slot size)
 * 184    4  payload count, 1..4
 * 188    4  0
 * 192  4x48 payloads: kind, file offset, size, 0, SHA-256 of the bytes
 * 384   96  signature: kind (0 = none, the only one so far), length, 88 bytes
 * 480   32  SHA-256 of bytes 0..479
 *
 * Payloads follow the header in file order, non-overlapping, the last one
 * ending at the end of the file.
 */
#ifndef USBNIC_FW_HEADER_H
#define USBNIC_FW_HEADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FWH_SIZE        512u
#define FWH_MAX_PAYLOAD 4u

/* payload kinds */
#define FWH_KIND_RP2350_IMAGE   1u   /* RP2350 partition image, TBYB, runs from either slot */
#define FWH_KIND_RP2040_SLOT_A  2u   /* RP2040 image linked for slot A (phase 6 step 6) */
#define FWH_KIND_RP2040_SLOT_B  3u   /* ... for slot B */

typedef struct {
    uint32_t kind, offset, size;
    uint8_t  sha256[32];
} fwh_payload_t;

typedef struct {
    uint32_t      file_size;
    char          chip[16], board[32], app[32], version[48], date[24];
    uint32_t      boot_kb, slot_kb;
    uint32_t      n_payloads;
    fwh_payload_t payload[FWH_MAX_PAYLOAD];
} fwh_t;

/* Parse and check the header on its own (magic, its hash, text fields,
 * payload table). false: why says what is wrong. */
bool fwh_parse(const uint8_t h[FWH_SIZE], fwh_t *out, char *why, size_t whymax);

/* Is the file for this device? Chip, board and layout must match and a
 * payload of kind must exist and fit a slot of slot_size bytes. Returns
 * its index, or -1 with why set. */
int fwh_select(const fwh_t *f, const char *chip, const char *board, uint32_t boot_kb, uint32_t slot_kb,
               uint32_t kind, uint32_t slot_size, char *why, size_t whymax);

#endif
