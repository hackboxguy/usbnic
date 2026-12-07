/* SPDX-License-Identifier: Apache-2.0 */
/* core/diag/quiet_gate.c: the flight recorder's soft hold-off and its cap. */
#include "quiet_gate.h"
#include "utest.h"

static bool ok_val = true;
static int ok_calls;
static bool ok_now(void) { ok_calls++; return ok_val; }

#define STEP(g, w, p, b, t) quiet_gate_step(g, w, p, b, ok_now, t)

int main(void) {
    quiet_gate_t g = {0};

    /* nothing pending: never a go, nothing counted */
    CHECK(!STEP(&g, true, false, false, 1000));
    CHECK(!STEP(&g, false, false, false, 1000));
    CHECK_EQ_INT(g.deferred, 0);

    /* no quiet wish: a pending write goes unless hard-blocked; the app is not asked */
    ok_calls = 0;
    CHECK(STEP(&g, false, true, false, 1000));
    CHECK(!STEP(&g, false, true, true, 1000));
    CHECK_EQ_INT(ok_calls, 0);
    CHECK_EQ_INT(g.deferred, 0);
    CHECK(!STEP(&g, false, false, false, 1000));       /* written */

    /* quiet wanted: held, counted once per write */
    uint32_t t = 10000;
    CHECK(!STEP(&g, true, true, false, t));
    CHECK(g.held);
    CHECK_EQ_INT(g.deferred, 1);
    CHECK(!STEP(&g, true, true, false, t + QUIET_CAP_MS - 1));
    CHECK_EQ_INT(g.deferred, 1);
    CHECK_EQ_INT(g.forced_n, 0);

    /* at the cap, but hard-blocked: no forced write, the app is not asked */
    ok_calls = 0;
    CHECK(!STEP(&g, true, true, true, t + QUIET_CAP_MS));
    CHECK_EQ_INT(ok_calls, 0);
    CHECK_EQ_INT(g.forced_n, 0);

    /* at the cap, the app vetoes the moment: still held */
    ok_val = false;
    CHECK(!STEP(&g, true, true, false, t + QUIET_CAP_MS));
    CHECK(!STEP(&g, true, true, false, t + QUIET_CAP_MS + 5000));
    CHECK(g.held);
    CHECK_EQ_INT(g.forced_n, 0);

    /* the app agrees: one write goes, counted once */
    ok_val = true;
    CHECK(STEP(&g, true, true, false, t + QUIET_CAP_MS + 6000));
    CHECK(!g.held);
    CHECK_EQ_INT(g.forced_n, 1);
    /* its later steps go too, each only when the app agrees and not blocked */
    CHECK(STEP(&g, true, true, false, t + QUIET_CAP_MS + 6001));
    ok_val = false;
    CHECK(!STEP(&g, true, true, false, t + QUIET_CAP_MS + 6002));
    ok_val = true;
    CHECK(!STEP(&g, true, true, true, t + QUIET_CAP_MS + 6003));
    CHECK(STEP(&g, true, true, false, t + QUIET_CAP_MS + 6004));
    CHECK_EQ_INT(g.forced_n, 1);
    CHECK(!STEP(&g, true, false, false, t + QUIET_CAP_MS + 6005));   /* written */

    /* the next write is held again, for a whole new cap */
    t = t + QUIET_CAP_MS + 10000;
    CHECK(!STEP(&g, true, true, false, t));
    CHECK_EQ_INT(g.deferred, 2);
    CHECK(!STEP(&g, true, true, false, t + QUIET_CAP_MS - 1));
    CHECK(STEP(&g, true, true, false, t + QUIET_CAP_MS));
    CHECK_EQ_INT(g.forced_n, 2);
    CHECK(!STEP(&g, true, false, false, t + QUIET_CAP_MS + 1));

    /* the wish ends while a write is held: it goes at once */
    t += 2 * QUIET_CAP_MS;
    CHECK(!STEP(&g, true, true, false, t));
    CHECK_EQ_INT(g.deferred, 3);
    CHECK(STEP(&g, false, true, false, t + 100));
    CHECK(!g.held);
    CHECK_EQ_INT(g.forced_n, 2);
    CHECK(!STEP(&g, false, false, false, t + 200));

    /* uint32 wrap of the millisecond clock, and now == 0 */
    quiet_gate_t w = {0};
    CHECK(!STEP(&w, true, true, false, 0));
    CHECK(!STEP(&w, true, true, false, 1));
    CHECK(!STEP(&w, true, true, false, QUIET_CAP_MS - 1));
    CHECK(STEP(&w, true, true, false, QUIET_CAP_MS));
    quiet_gate_t w2 = {0};
    CHECK(!STEP(&w2, true, true, false, 0xFFFFFF00u));
    CHECK(STEP(&w2, true, true, false, 0xFFFFFF00u + QUIET_CAP_MS));   /* wrapped */

    /* no moment check (NULL): the cap alone decides */
    quiet_gate_t n = {0};
    CHECK(!quiet_gate_step(&n, true, true, false, NULL, 5));
    CHECK(quiet_gate_step(&n, true, true, false, NULL, 5 + QUIET_CAP_MS));
    CHECK(!quiet_gate_step(&n, true, true, true, NULL, 6 + QUIET_CAP_MS));   /* busy wins */

    UTEST_MAIN_END();
}
