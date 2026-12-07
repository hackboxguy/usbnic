/* SPDX-License-Identifier: Apache-2.0 */
#include "quiet_gate.h"

bool quiet_gate_step(quiet_gate_t *g, bool wanted, bool pending, bool blocked,
                     bool (*ok_now)(void), uint32_t now_ms) {
    if (!pending) {                          /* nothing to write: the next one starts afresh */
        g->holding = false;
        g->forced = false;
        g->held = false;
        return false;
    }
    if (!wanted) {
        g->held = false;
        return !blocked;
    }
    if (!g->holding) {                       /* this write is held for the first time */
        g->holding = true;
        g->since_ms = now_ms;
        g->deferred++;
    }
    if (blocked) return false;
    if (!g->forced && now_ms - g->since_ms >= QUIET_CAP_MS && (!ok_now || ok_now())) {
        g->forced = true;
        g->forced_n++;
        g->held = false;
        return true;
    }
    if (g->forced && (!ok_now || ok_now())) {   /* the rest of a forced write, step by step */
        g->held = false;
        return true;
    }
    g->held = true;
    return false;
}
