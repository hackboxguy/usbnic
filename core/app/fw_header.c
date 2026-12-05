/* SPDX-License-Identifier: Apache-2.0 */
/* .fw header checks (fw_header.h). Pure: no flash, no I/O. */
#include "fw_header.h"

#include <stdio.h>
#include <string.h>

#include "sha256.h"

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* NUL-terminated within n bytes, printable ASCII, zero-padded after */
static bool text(const uint8_t *p, size_t n, char *out) {
    size_t len = 0;
    while (len < n && p[len]) len++;
    if (len == 0 || len == n) return false;
    for (size_t i = 0; i < len; i++)
        if (p[i] < 0x20 || p[i] > 0x7e || p[i] == '"' || p[i] == '\\') return false;
    for (size_t i = len; i < n; i++)
        if (p[i]) return false;
    memcpy(out, p, len + 1);
    return true;
}

#define WHY(...) (snprintf(why, whymax, __VA_ARGS__), false)

bool fwh_parse(const uint8_t h[FWH_SIZE], fwh_t *f, char *why, size_t whymax) {
    memset(f, 0, sizeof *f);
    if (memcmp(h, "USBNICFW", 8) != 0) return WHY("not a usbnic .fw file");
    if (le32(h + 8) != 1) return WHY(".fw format %lu is not supported", (unsigned long)le32(h + 8));
    if (le32(h + 12) != FWH_SIZE) return WHY("bad .fw header size");
    uint8_t d[32];
    sha256(h, 480, d);
    if (memcmp(d, h + 480, 32) != 0) return WHY(".fw header is damaged (hash)");
    if (le32(h + 20) != 0) return WHY(".fw flags not supported");
    if (le32(h + 384) != 0) return WHY("signed .fw files are not supported yet");
    if (!text(h + 24, 16, f->chip) || !text(h + 40, 32, f->board) || !text(h + 72, 32, f->app) ||
        !text(h + 104, 48, f->version) || !text(h + 152, 24, f->date))
        return WHY("bad text field in the .fw header");
    f->file_size = le32(h + 16);
    f->boot_kb = le32(h + 176);
    f->slot_kb = le32(h + 180);
    f->n_payloads = le32(h + 184);
    if (f->n_payloads < 1 || f->n_payloads > FWH_MAX_PAYLOAD) return WHY("bad .fw payload count");
    uint32_t end = FWH_SIZE;
    for (uint32_t i = 0; i < f->n_payloads; i++) {
        const uint8_t *e = h + 192 + 48 * i;
        fwh_payload_t *p = &f->payload[i];
        p->kind = le32(e);
        p->offset = le32(e + 4);
        p->size = le32(e + 8);
        memcpy(p->sha256, e + 16, 32);
        if (!p->kind || !p->size || p->offset < end || p->size > f->file_size ||
            p->offset > f->file_size - p->size)
            return WHY("bad .fw payload table");
        end = p->offset + p->size;
    }
    if (end != f->file_size) return WHY("bad .fw payload table");
    return true;
}

int fwh_select(const fwh_t *f, const char *chip, const char *board, uint32_t boot_kb, uint32_t slot_kb,
               uint32_t kind, uint32_t slot_size, char *why, size_t whymax) {
    if (strcmp(f->chip, chip) != 0) {
        snprintf(why, whymax, "file is for chip %s, this is %s", f->chip, chip);
        return -1;
    }
    if (strcmp(f->board, board) != 0) {
        snprintf(why, whymax, "file is for board %s, this is %s", f->board, board);
        return -1;
    }
    if (f->boot_kb != boot_kb || f->slot_kb != slot_kb) {
        snprintf(why, whymax, "file is for another flash layout (%lu+%lu KB slots, here %lu+%lu)",
                 (unsigned long)f->boot_kb, (unsigned long)f->slot_kb, (unsigned long)boot_kb,
                 (unsigned long)slot_kb);
        return -1;
    }
    for (uint32_t i = 0; i < f->n_payloads; i++) {
        if (f->payload[i].kind != kind) continue;
        if (f->payload[i].size > slot_size) {
            snprintf(why, whymax, "image of %lu bytes does not fit the %lu-byte slot",
                     (unsigned long)f->payload[i].size, (unsigned long)slot_size);
            return -1;
        }
        return (int)i;
    }
    snprintf(why, whymax, "no image for this slot in the file");
    return -1;
}
