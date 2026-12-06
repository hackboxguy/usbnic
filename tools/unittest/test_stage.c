// SPDX-License-Identifier: Apache-2.0
// RP2040 boot stage: the slot checks and the stage's choice
// (ports/rp2/stage/stage_logic.h, the same header the stage and the
// firmware's port compile), for every combination of slot states and
// scratch values, and over update life cycles with resets and power cuts.
#include <string.h>

#include "stage_logic.h"
#include "utest.h"

#define A_XIP   0x10001000u
#define B_XIP   0x100F0000u
#define SLOT_SZ (956u * 1024u)

static stage_slot_hdr_t hdr(uint32_t link) {
    stage_slot_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = STAGE_SLOT_MAGIC;
    h.version = STAGE_SLOT_VERSION;
    h.link = link;
    h.bought = h.bought_inv = STAGE_NOT_BOUGHT;
    return h;
}

static stage_slot_t rd(const stage_slot_hdr_t *h, uint32_t sp, uint32_t pc, uint32_t xip) {
    return stage_slot_read(h, sp, pc, xip, SLOT_SZ);
}

static void test_slot_read(void) {
    stage_slot_hdr_t h = hdr(A_XIP);
    const uint32_t sp = 0x20042000u, pc = A_XIP + 0x1c1u;
    stage_slot_t s = rd(&h, sp, pc, A_XIP);
    CHECK(s.valid && !s.bought);

    h.bought = 7; h.bought_inv = ~7u;
    s = rd(&h, sp, pc, A_XIP);
    CHECK(s.valid && s.bought && s.gen == 7);
    h.bought_inv = ~7u ^ 0x10u;                      /* torn program of the buy */
    CHECK(!rd(&h, sp, pc, A_XIP).bought);
    h.bought = 7; h.bought_inv = STAGE_NOT_BOUGHT;   /* only the first word programmed */
    CHECK(!rd(&h, sp, pc, A_XIP).bought);
    h.bought = 0; h.bought_inv = ~0u;                /* generation 0 is not used */
    CHECK(!rd(&h, sp, pc, A_XIP).bought);

    h = hdr(A_XIP);
    CHECK(!rd(&h, sp, pc, B_XIP).valid);              /* slot-A link in slot B */
    h.magic ^= 1;
    CHECK(!rd(&h, sp, pc, A_XIP).valid);
    h = hdr(A_XIP); h.version = 2;
    CHECK(!rd(&h, sp, pc, A_XIP).valid);
    h = hdr(A_XIP);
    CHECK(!rd(&h, 0x20042004u, pc, A_XIP).valid);    /* SP past SRAM */
    CHECK(!rd(&h, 0x1fffffffu, pc, A_XIP).valid);
    CHECK(!rd(&h, sp - 2, pc, A_XIP).valid);          /* unaligned SP */
    CHECK(!rd(&h, sp, pc & ~1u, A_XIP).valid);        /* not thumb */
    CHECK(!rd(&h, sp, A_XIP + 0xffu, A_XIP).valid);   /* reset vector in the header */
    CHECK(!rd(&h, sp, A_XIP + SLOT_SZ + 1, A_XIP).valid);
    CHECK(rd(&h, sp, A_XIP + SLOT_SZ - 1, A_XIP).valid);

    /* erased flash */
    stage_slot_hdr_t e;
    memset(&e, 0xff, sizeof e);
    CHECK(!rd(&e, 0xffffffffu, 0xffffffffu, A_XIP).valid);
}

/* A buy cut off by a power loss (or read back with weakly programmed bits):
 * each of the 64 bits that the buy takes from 1 to 0 may still read 1. Every
 * such pattern reads either as the intended generation or as not bought, never
 * as another generation: a 0 bit in `bought` that is not in gen has its 1 in
 * bought_inv, which no partial program can make. */
static void test_torn_buy(void) {
    const uint32_t sp = 0x20042000u, pc = A_XIP + 0x1c1u;
    const uint32_t gens[] = {1, 2, 3, 42, 0x7fffffffu, 0x80000000u, 0xfffffffeu, 0x00ff00ffu};
    uint32_t x = 12345, bought = 0, torn = 0;
    for (unsigned g = 0; g < sizeof gens / sizeof gens[0]; g++)
        for (int i = 0; i < 20000; i++) {
            x = x * 1103515245u + 12345u;
            uint32_t m1 = x;                             /* bits of `bought` not yet programmed */
            x = x * 1103515245u + 12345u;
            uint32_t m2 = x;
            if (i % 4 == 1) m1 = 0;                      /* first word done, second not started */
            if (i % 4 == 2) m2 = 0xffffffffu;
            if (i % 4 == 3) m1 >>= (i % 31), m2 = ~0u << (i % 31);   /* cut off in a bit order */
            stage_slot_hdr_t h = hdr(A_XIP);
            h.bought = gens[g] | m1;
            h.bought_inv = ~gens[g] | m2;
            stage_slot_t s = rd(&h, sp, pc, A_XIP);
            if (s.bought) { bought++; CHECK(s.gen == gens[g] && !(m1 & ~gens[g]) && !(m2 & gens[g])); }
            else torn++;
            CHECK(s.valid);
        }
    CHECK(bought > 0 && torn > 0);
}

/* the slot states the stage can see */
enum { S_EMPTY, S_TRIAL, S_BOUGHT1, S_BOUGHT2, S_BOUGHT_MAX, S_N };
static stage_slot_t mk(int k) {
    stage_slot_t s = {false, false, 0};
    if (k == S_EMPTY) return s;
    s.valid = true;
    if (k == S_TRIAL) return s;
    s.bought = true;
    s.gen = k == S_BOUGHT1 ? 1 : k == S_BOUGHT2 ? 2 : 0xfffffffeu;
    return s;
}

static void test_every_combination(void) {
    const uint32_t scratch2[] = {
        0, 0xffffffffu, 0x12345678u,
        STAGE_REQ_TRIAL, STAGE_REQ_TRIAL + 1, STAGE_REQ_TRIAL + 2,
        STAGE_RAN_TRIAL, STAGE_RAN_TRIAL + 1, STAGE_RAN_NORMAL, STAGE_RAN_NORMAL + 1,
    };
    int combos = 0;
    for (int a = 0; a < S_N; a++)
        for (int b = 0; b < S_N; b++)
            for (unsigned i = 0; i < sizeof scratch2 / sizeof scratch2[0]; i++)
                for (int good_inv = 0; good_inv < 2; good_inv++) {
                    stage_slot_t s[2] = {mk(a), mk(b)};
                    uint32_t s2 = scratch2[i], s3 = good_inv ? ~s2 : 0;
                    stage_pick_t p = stage_pick(s, s2, s3);
                    combos++;
                    int req = (s2 == STAGE_REQ_TRIAL || s2 == STAGE_REQ_TRIAL + 1) && good_inv ? (int)(s2 & 1) : -1;
                    /* what it boots is valid; nothing to boot -> bootloader */
                    CHECK(p.slot == -1 || s[p.slot].valid);
                    if (req >= 0 && s[req].valid) {
                        CHECK(p.slot == req);
                        CHECK(p.trial == !s[req].bought);
                    } else {
                        /* no (usable) request: only bought images, newer generation, tie to A */
                        bool ba = s[0].valid && s[0].bought, bb = s[1].valid && s[1].bought;
                        int want = ba && bb ? ((int32_t)(s[1].gen - s[0].gen) > 0 ? 1 : 0) : ba ? 0 : bb ? 1 : -1;
                        CHECK(p.slot == want);
                        CHECK(!p.trial);
                    }
                    /* the request is used up, and the record of what happened says it */
                    CHECK(p.scratch3 == 0);
                    if (p.slot >= 0)
                        CHECK(p.scratch2 == (p.trial ? STAGE_RAN_TRIAL : STAGE_RAN_NORMAL) + (uint32_t)p.slot);
                    else
                        CHECK(p.scratch2 == 0);
                    /* any reset after this boot (crash, hang, deliberate reset) never runs a trial again */
                    stage_pick_t q = stage_pick(s, p.scratch2, p.scratch3);
                    CHECK(!q.trial);
                    /* a power cut clears scratch: never a trial either */
                    CHECK(!stage_pick(s, 0, 0).trial);
                }
    CHECK(combos == S_N * S_N * 10 * 2);
}

static void test_generations(void) {
    stage_slot_t s[2] = {mk(S_BOUGHT1), mk(S_BOUGHT2)};
    CHECK(stage_pick(s, 0, 0).slot == 1);
    s[0].gen = 3;
    CHECK(stage_pick(s, 0, 0).slot == 0);
    s[0].gen = s[1].gen = 5;
    CHECK(stage_pick(s, 0, 0).slot == 0);              /* tie: A */
    s[0].gen = 0xfffffffeu; s[1].gen = 1;              /* wrapped: 1 was bought after 0xfffffffe */
    CHECK(stage_pick(s, 0, 0).slot == 1);

    stage_slot_t other = mk(S_EMPTY);
    CHECK(stage_next_gen(&other) == 1);
    other = mk(S_TRIAL);
    CHECK(stage_next_gen(&other) == 1);
    other = mk(S_BOUGHT2);
    CHECK(stage_next_gen(&other) == 3);
    other.gen = 0xfffffffeu;                           /* next would be the erased value: skip it */
    CHECK(stage_next_gen(&other) == 1);
    other.gen = 0xfffffffdu;
    CHECK(stage_next_gen(&other) == 0xfffffffeu);
}

/* ---- life cycle: the old image in one slot, an update into the other.
 * Models the flash (slot states) and scratch across boots, with the
 * firmware's steps (ports/rp2/port.c + core/app/fwupdate.c) reduced to what
 * the stage sees. */
typedef struct {
    stage_slot_t slot[2];
    uint32_t s2, s3;
    int booted;
    bool trial;
} model_t;

static void boot(model_t *d) {
    stage_pick_t p = stage_pick(d->slot, d->s2, d->s3);
    d->s2 = p.scratch2;
    d->s3 = p.scratch3;
    d->booted = p.slot;
    d->trial = p.trial;
}
static void power_cut(model_t *d) { d->s2 = d->s3 = 0; boot(d); }
static void watchdog_reset(model_t *d) { boot(d); }
static void request(model_t *d, int slot) {        /* port_fw_boot_slot */
    d->s2 = STAGE_REQ_TRIAL + (uint32_t)slot;
    d->s3 = ~d->s2;
    boot(d);
}
static void buy(model_t *d) {                       /* port_fw_buy */
    int r = d->booted;
    d->slot[r].bought = true;
    d->slot[r].gen = stage_next_gen(&d->slot[r ^ 1]);
}

static void test_life_cycle(void) {
    for (int old = 0; old < 2; old++) {
        int nw = old ^ 1;
        /* every point a reset can come at, by power cut or watchdog */
        for (int cut = 0; cut < 7; cut++)
            for (int wd = 0; wd < 2; wd++) {
                model_t d;
                memset(&d, 0, sizeof d);
                d.slot[old] = mk(S_BOUGHT1);
                d.slot[old].gen = 41;
                boot(&d);
                CHECK(d.booted == old && !d.trial);
                bool reached_buy = false;
                for (int step = 0;; step++) {
                    if (step == cut) {
                        if (wd) watchdog_reset(&d); else power_cut(&d);
                        break;
                    }
                    if (step == 0) { d.slot[nw] = mk(S_EMPTY); continue; }          /* upload: erasing */
                    if (step == 1) { d.slot[nw] = mk(S_EMPTY); continue; }          /* half written: no valid header yet */
                    if (step == 2) { d.slot[nw] = mk(S_TRIAL); continue; }          /* written and verified */
                    if (step == 3) { request(&d, nw); CHECK(d.booted == nw && d.trial); continue; }
                    if (step == 4) { buy(&d); reached_buy = true; continue; }
                    /* (a buy cut off before it reads back: the slot reads as a
                     * trial image, test_torn_buy; the same as a cut at step 4) */
                    if (step == 5) { d.slot[old] = mk(S_EMPTY); continue; }         /* the old slot erased */
                    break;                                                          /* done */
                }
                /* after any reset: a bought image runs, never a trial */
                CHECK(!d.trial);
                CHECK(d.booted == (reached_buy ? nw : old));
                CHECK(d.slot[d.booted].valid && d.slot[d.booted].bought);
                /* and again: stable */
                power_cut(&d);
                CHECK(d.booted == (reached_buy ? nw : old) && !d.trial);
            }
    }
    /* a torn buy (power lost during the program): the slot still reads as a
     * trial image; the next boot (no request) runs the old image, whose boot
     * check then records "reverted" and erases the slot */
    for (int wd = 0; wd < 2; wd++) {
        model_t d;
        memset(&d, 0, sizeof d);
        d.slot[0] = mk(S_BOUGHT1);
        boot(&d);
        d.slot[1] = mk(S_TRIAL);
        request(&d, 1);
        CHECK(d.booted == 1 && d.trial);
        /* the program of bought/bought_inv cut off: not bought (test_torn_buy) */
        if (wd) watchdog_reset(&d); else power_cut(&d);
        CHECK(d.booted == 0 && !d.trial);
    }
    /* a lone image never bought (the old slot erased by hand): bootloader, as on RP2350 */
    model_t d;
    memset(&d, 0, sizeof d);
    d.slot[1] = mk(S_TRIAL);
    request(&d, 1);
    CHECK(d.booted == 1 && d.trial);
    watchdog_reset(&d);
    CHECK(d.booted == -1);
    /* a request for an empty or broken slot boots the bought image normally */
    memset(&d, 0, sizeof d);
    d.slot[0] = mk(S_BOUGHT1);
    request(&d, 1);
    CHECK(d.booted == 0 && !d.trial);
    /* a request for a bought image (a forward, RP2350 style) boots it, not on trial */
    d.slot[1] = mk(S_BOUGHT2);
    d.slot[0].gen = 9;
    request(&d, 1);
    CHECK(d.booted == 1 && !d.trial);
}

int main(void) {
    test_slot_read();
    test_torn_buy();
    test_every_combination();
    test_generations();
    test_life_cycle();
    UTEST_MAIN_END();
}
