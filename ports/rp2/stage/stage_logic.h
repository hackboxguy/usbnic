/* SPDX-License-Identifier: Apache-2.0 */
/* RP2040 boot stage: slot header and the stage's choice, shared by the
 * stage (ports/rp2/stage/stage.c), the firmware's port (ports/rp2/port.c)
 * and the host unit test (tools/unittest/test_stage.c). Pure C, no SDK.
 *
 * Flash (2 MB): [boot2 + stage 4 KB | slot A | slot B | update record |
 * jobstore | recorder]. Every app is linked twice, at A and at B; an image
 * runs only from the slot it is linked for. The stage never writes flash.
 *
 * Each slot starts with a 256-byte header (struct below), the vector table
 * follows at +0x100. The build leaves `bought` and `bought_inv` erased
 * (0xffffffff): such an image is a trial image. The buy programs a
 * generation into them (bits 1 -> 0 only, no erase); the install UF2 writes
 * slot A with generation 1. Of two bought images the stage boots the higher
 * generation (the one bought last).
 *
 * Watchdog scratch 2 and 3 carry the one-shot request to boot a slot on
 * trial (the old image writes it, then resets by watchdog). The stage
 * consumes it on every boot and leaves what it did in scratch 2, so:
 *  - a crash, hang or deliberate reset on trial boots the bought image
 *    again (the request is gone): the update reverts;
 *  - a power cut on trial does the same (scratch is cleared at power-on);
 * one trial per update, as the RP2350 boot ROM does it. */
#ifndef USBNIC_STAGE_LOGIC_H
#define USBNIC_STAGE_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

#define STAGE_SLOT_MAGIC     0x544c5355u    /* "USLT" */
#define STAGE_SLOT_VERSION   1u
#define STAGE_HDR_SIZE       256u           /* the vector table follows */
#define STAGE_NOT_BOUGHT     0xffffffffu

typedef struct {
    uint32_t magic;                         /* STAGE_SLOT_MAGIC */
    uint32_t version;                       /* STAGE_SLOT_VERSION */
    uint32_t link;                          /* XIP address of this header: the slot it is linked for */
    uint32_t reserved[59];                  /* 0 */
    uint32_t bought;                        /* generation, or STAGE_NOT_BOUGHT */
    uint32_t bought_inv;                    /* ~bought once bought */
} stage_slot_hdr_t;
_Static_assert(sizeof(stage_slot_hdr_t) == STAGE_HDR_SIZE, "slot header is one 256-byte flash page");
#define STAGE_BOUGHT_OFFSET  248u           /* offsetof(stage_slot_hdr_t, bought) */

/* watchdog scratch 2 (scratch 3: its complement while it is a request) */
#define STAGE_REQ_TRIAL      0x54524930u    /* "0IRT" + slot: boot this slot on trial, once */
#define STAGE_RAN_TRIAL      0x4c495230u    /* + slot: the stage booted it on trial */
#define STAGE_RAN_NORMAL     0x4d524e30u    /* + slot: the stage booted it normally */

/* What the stage read about one slot. */
typedef struct {
    bool     valid;                         /* header, link address and vector table check out */
    bool     bought;
    uint32_t gen;                           /* if bought */
} stage_slot_t;

/* Header and vector table checks, from the words read at the slot start
 * (hdr) and at +0x100 (sp, pc). slot_xip: the slot's XIP address. */
static inline stage_slot_t stage_slot_read(const stage_slot_hdr_t *hdr, uint32_t sp, uint32_t pc,
                                           uint32_t slot_xip, uint32_t slot_size) {
    stage_slot_t s = {false, false, 0};
    if (hdr->magic != STAGE_SLOT_MAGIC || hdr->version != STAGE_SLOT_VERSION || hdr->link != slot_xip)
        return s;
    /* initial SP in SRAM (or its end), reset handler thumb code inside the slot */
    if (sp < 0x20000000u || sp > 0x20042000u || sp % 4 || !(pc & 1u) ||
        pc < slot_xip + STAGE_HDR_SIZE || pc >= slot_xip + slot_size)
        return s;
    s.valid = true;
    if (hdr->bought != STAGE_NOT_BOUGHT && hdr->bought != 0 && hdr->bought_inv == ~hdr->bought) {
        s.bought = true;
        s.gen = hdr->bought;
    }
    return s;
}

typedef struct {
    int      slot;                          /* 0 = A, 1 = B, -1: nothing to boot (bootloader) */
    bool     trial;                         /* booted on trial (scratch 2 says so) */
    uint32_t scratch2, scratch3;            /* to write before booting */
} stage_pick_t;

/* The stage's whole decision. */
static inline stage_pick_t stage_pick(const stage_slot_t s[2], uint32_t scratch2, uint32_t scratch3) {
    stage_pick_t p = {-1, false, 0, 0};
    int req = (scratch2 & ~1u) == STAGE_REQ_TRIAL && scratch3 == ~scratch2 ? (int)(scratch2 & 1u) : -1;
    if (req >= 0 && s[req].valid) {
        p.slot = req;                       /* asked for (a bought one too: then not on trial) */
    } else if (s[0].valid && s[0].bought && s[1].valid && s[1].bought) {
        p.slot = (int32_t)(s[1].gen - s[0].gen) > 0 ? 1 : 0;   /* bought last; a tie goes to A */
    } else if (s[0].valid && s[0].bought) {
        p.slot = 0;
    } else if (s[1].valid && s[1].bought) {
        p.slot = 1;
    }
    if (p.slot >= 0) {
        p.trial = !s[p.slot].bought;
        p.scratch2 = (p.trial ? STAGE_RAN_TRIAL : STAGE_RAN_NORMAL) + (uint32_t)p.slot;
    }
    return p;
}

/* The generation a newly bought image gets: after the other slot's. */
static inline uint32_t stage_next_gen(const stage_slot_t *other) {
    uint32_t g = other->valid && other->bought ? other->gen + 1 : 1;
    return g == 0 || g == STAGE_NOT_BOUGHT ? 1 : g;
}

#endif
