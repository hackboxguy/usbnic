/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BUSY_LOG_H
#define BUSY_LOG_H
/* Which of the app's busy/idle changes (usbnic_set_busy) get a log line.
 * Pure logic, tested on the host (tools/unittest). The busy state itself
 * is not touched here: only how much of it the 8 KB log sees.
 *
 * Rule: a busy start is logged only if no busy start was logged in the
 * last BUSY_LOG_GAP_MS (and says how many periods since went unlogged); its
 * end is logged with the busy time; the end of an unlogged period is logged
 * only if it lasted BUSY_LOG_LONG_MS or more; every start is counted
 * (busy_toggles in /api/info). */
#include <stdbool.h>
#include <stdint.h>

#define BUSY_LOG_GAP_MS  60000u
#define BUSY_LOG_LONG_MS 5000u

typedef struct {
    bool     busy;
    bool     logged;        /* this period's start was logged */
    bool     any;           /* a start has been logged since boot */
    uint32_t since_ms;      /* start of this period */
    uint32_t last_ms;       /* the last logged start */
    uint32_t toggles;       /* busy starts since boot */
    uint32_t unlogged;      /* starts not logged since the last logged one */
} busy_log_t;

typedef enum { BUSY_LOG_NONE, BUSY_LOG_START, BUSY_LOG_END } busy_log_line_t;

/* On every usbnic_set_busy(b). Returns the line to write, if any. For
 * START, *n is the number of periods not logged before it; for END, the
 * busy time in ms. */
busy_log_line_t busy_log_step(busy_log_t *s, bool busy, uint32_t now_ms, uint32_t *n);

#endif
