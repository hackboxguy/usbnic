/* SPDX-License-Identifier: Apache-2.0 */
#ifndef QUIET_GATE_H
#define QUIET_GATE_H
/* The flight recorder's soft hold-off (usbnic_set_quiet_wanted() in
 * usbnic/app.h). Pure logic, tested on the host (tools/unittest).
 *
 * While the app wants quiet, a due recorder write waits. Unlike the app's
 * busy state this hold is capped: after QUIET_CAP_MS of holding one pending
 * write, the gate lets that write through (all its steps, one per main-loop
 * pass), but only at moments the app's check (ok_now) agrees to. Then it
 * holds again. A hard block (busy, host SETUP traffic) always wins: the gate
 * never lets a write through while blocked, forced or not. */
#include <stdbool.h>
#include <stdint.h>

/* 5 minutes: a keep-alive client may run for hours; one write in five
 * minutes keeps the recorder's 60 s cadence within a few snapshots and is
 * one ~37 ms pause per sector (rp2040) at a moment the app chose. */
#define QUIET_CAP_MS (5u * 60u * 1000u)

typedef struct {
    bool     holding;    /* the pending write has been held at least once */
    uint32_t since_ms;   /* since then */
    bool     forced;     /* the cap let the pending write through */
    bool     held;       /* held off by the quiet wish at the last step */
    uint32_t deferred;   /* writes held off at least once by the quiet wish */
    uint32_t forced_n;   /* writes let through by the cap */
} quiet_gate_t;

/* Once per main-loop pass. wanted: the app wants quiet; pending: a recorder
 * write is due or under way; blocked: a hard block is in force; ok_now: the
 * app's moment check (NULL = any moment), asked only when the cap would let
 * a write through. Returns true when the pending write may run a step now. */
bool quiet_gate_step(quiet_gate_t *g, bool wanted, bool pending, bool blocked,
                     bool (*ok_now)(void), uint32_t now_ms);

#endif
