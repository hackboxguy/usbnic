/* SPDX-License-Identifier: Apache-2.0 */
#include "can_timing.h"

/* the split for n TQ, or false. Constraints (MCP2515 data sheet, 5.3):
 * prop 1..8, ps1 1..8, ps2 2..8, ps2 <= prop + ps1, sjw 1 <= ps2 */
static bool split(unsigned n, can_timing_t *t) {
    unsigned sp = (n * 7 + 4) / 8;             /* TQ up to the sample point, 87.5 % rounded */
    unsigned ps2 = n - sp;
    if (ps2 < 2) ps2 = 2;
    unsigned x = n - 1 - ps2;                  /* prop + ps1 */
    if (x > 16) { x = 16; ps2 = n - 1 - x; }
    if (ps2 > 8 || x < 2 || ps2 > x) return false;
    unsigned prop = x * 2 / 5;
    if (prop < 1) prop = 1;
    unsigned ps1 = x - prop;
    if (ps1 > 8) { ps1 = 8; prop = x - 8; }
    if (prop > 8) return false;
    t->tq = (uint8_t)n;
    t->prop = (uint8_t)prop;
    t->ps1 = (uint8_t)ps1;
    t->ps2 = (uint8_t)ps2;
    t->sjw = 1;
    t->sp_permille = (uint16_t)((1 + prop + ps1) * 1000 / n);
    return true;
}

static unsigned dist(unsigned sp) { return sp > 875 ? sp - 875 : 875 - sp; }

bool can_timing_mcp2515(uint32_t osc_hz, uint32_t bitrate, can_timing_t *out) {
    if (!bitrate || !osc_hz) return false;
    bool found = false;
    can_timing_t best = {0};
    for (unsigned brp = 0; brp < 64; brp++) {
        uint64_t div = 2ull * (brp + 1) * bitrate;
        if (osc_hz % div) continue;
        uint64_t n = osc_hz / div;
        if (n < 8 || n > 25) continue;
        can_timing_t t;
        if (!split((unsigned)n, &t)) continue;
        t.brp = (uint8_t)brp;
        if (!found || dist(t.sp_permille) < dist(best.sp_permille) ||
            (dist(t.sp_permille) == dist(best.sp_permille) && t.tq > best.tq)) {
            best = t;
            found = true;
        }
    }
    if (!found) return false;
    best.cnf1 = (uint8_t)(((best.sjw - 1) << 6) | best.brp);
    best.cnf2 = (uint8_t)(0x80 | ((best.ps1 - 1) << 3) | (best.prop - 1));   /* BTLMODE: PS2 from CNF3 */
    best.cnf3 = (uint8_t)(best.ps2 - 1);
    *out = best;
    return true;
}
