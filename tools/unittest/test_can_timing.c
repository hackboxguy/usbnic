/* SPDX-License-Identifier: Apache-2.0 */
/* apps/can/can_timing.c: MCP2515 bit timing. */
#include "can_timing.h"
#include "utest.h"

static void row(uint32_t rate, unsigned brp, unsigned tq, unsigned prop, unsigned ps1, unsigned ps2, unsigned sp,
                uint8_t c1, uint8_t c2, uint8_t c3) {
    can_timing_t t;
    CHECK(can_timing_mcp2515(16000000, rate, &t));
    CHECK_EQ_INT(t.brp, brp);
    CHECK_EQ_INT(t.tq, tq);
    CHECK_EQ_INT(t.prop, prop);
    CHECK_EQ_INT(t.ps1, ps1);
    CHECK_EQ_INT(t.ps2, ps2);
    CHECK_EQ_INT(t.sp_permille, sp);
    CHECK_EQ_INT(t.cnf1, c1);
    CHECK_EQ_INT(t.cnf2, c2);
    CHECK_EQ_INT(t.cnf3, c3);
}

/* every result obeys the data sheet's rules and gives the rate exactly */
static void rules(uint32_t osc, uint32_t rate) {
    can_timing_t t;
    if (!can_timing_mcp2515(osc, rate, &t)) return;
    CHECK_EQ_INT(t.tq, 1 + t.prop + t.ps1 + t.ps2);
    CHECK(t.tq >= 8 && t.tq <= 25);
    CHECK(t.prop >= 1 && t.prop <= 8 && t.ps1 >= 1 && t.ps1 <= 8 && t.ps2 >= 2 && t.ps2 <= 8);
    CHECK(t.ps2 <= t.prop + t.ps1 && t.sjw <= t.ps2);
    CHECK(t.brp < 64);
    CHECK_EQ_INT((uint64_t)osc, 2ull * (t.brp + 1) * t.tq * rate);
    CHECK_EQ_INT(t.cnf1 & 0x3F, t.brp);
    CHECK_EQ_INT(((t.cnf2 >> 3) & 7) + 1, t.ps1);
    CHECK_EQ_INT((t.cnf2 & 7) + 1, t.prop);
    CHECK_EQ_INT((t.cnf3 & 7) + 1, t.ps2);
    CHECK(t.cnf2 & 0x80);
}

int main(void) {
    /* the design table (16 MHz crystal) */
    row(1000000, 0, 8, 2, 3, 2, 750, 0x00, 0x91, 0x01);   /* not 0x92: that is prop 3, 9 TQ */
    row(500000, 0, 16, 5, 8, 2, 875, 0x00, 0xBC, 0x01);
    row(250000, 1, 16, 5, 8, 2, 875, 0x01, 0xBC, 0x01);
    row(125000, 3, 16, 5, 8, 2, 875, 0x03, 0xBC, 0x01);

    /* every slcan rate (S0..S8) exists at 16 MHz, sample point 75..87.5 % */
    static const uint32_t s[] = {10000, 20000, 50000, 100000, 125000, 250000, 500000, 800000, 1000000};
    for (unsigned i = 0; i < sizeof s / sizeof s[0]; i++) {
        can_timing_t t;
        CHECK(can_timing_mcp2515(16000000, s[i], &t));
        CHECK(t.sp_permille >= 750 && t.sp_permille <= 875);
        if (s[i] <= 500000) CHECK_EQ_INT(t.sp_permille, 875);
        rules(16000000, s[i]);
        rules(8000000, s[i]);
        rules(20000000, s[i]);
    }
    /* no exact split: refused, never an approximate rate */
    can_timing_t t;
    CHECK(!can_timing_mcp2515(16000000, 333333, &t));
    CHECK(!can_timing_mcp2515(16000000, 2000000, &t));   /* 4 TQ: too few */
    CHECK(!can_timing_mcp2515(16000000, 0, &t));
    CHECK(!can_timing_mcp2515(16000000, 1000, &t));      /* would need BRP > 63 */
    CHECK(!can_timing_mcp2515(8000000, 1000000, &t));    /* 4 TQ at 8 MHz */
    for (uint32_t r = 5000; r <= 1000000; r += 2500) rules(16000000, r);
    UTEST_MAIN_END();
}
