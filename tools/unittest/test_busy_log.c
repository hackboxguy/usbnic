/* SPDX-License-Identifier: Apache-2.0 */
/* core/diag/busy_log.c: which busy/idle changes get a log line. */
#include "busy_log.h"
#include "utest.h"

static busy_log_line_t step(busy_log_t *s, bool b, uint32_t t, uint32_t *n) { return busy_log_step(s, b, t, n); }

/* a busy period of len ms every period ms, count times, from t0; returns lines written */
static int run(busy_log_t *s, uint32_t t0, uint32_t period, uint32_t len, int count,
               int *starts, int *ends, uint32_t *unlogged_sum) {
    uint32_t n;
    int lines = 0;
    for (int i = 0; i < count; i++) {
        uint32_t t = t0 + (uint32_t)i * period;
        if (step(s, true, t, &n) == BUSY_LOG_START) { lines++; (*starts)++; *unlogged_sum += n; }
        if (step(s, false, t + len, &n) == BUSY_LOG_END) { lines++; (*ends)++; }
    }
    return lines;
}

int main(void) {
    uint32_t n;

    /* the first period: both lines, the end with its length */
    busy_log_t s = {0};
    CHECK_EQ_INT(step(&s, false, 5, &n), BUSY_LOG_NONE);              /* idle -> idle: nothing */
    CHECK_EQ_INT(step(&s, true, 0, &n), BUSY_LOG_START); CHECK_EQ_INT(n, 0);
    CHECK_EQ_INT(step(&s, true, 10, &n), BUSY_LOG_NONE);              /* busy again: not a new period */
    CHECK_EQ_INT(step(&s, false, 1000, &n), BUSY_LOG_END); CHECK_EQ_INT(n, 1000);
    CHECK_EQ_INT(s.toggles, 1);

    /* the rig's load: 1 s busy every 1.5 s for 10 minutes */
    busy_log_t r = {0};
    int starts = 0, ends = 0;
    uint32_t sum = 0;
    int lines = run(&r, 0, 1500, 1000, 400, &starts, &ends, &sum);
    CHECK_EQ_INT(r.toggles, 400);
    CHECK_EQ_INT(starts, 10);                                         /* 0, 60, ... 540 s */
    CHECK_EQ_INT(ends, 10);                                           /* paired */
    CHECK_EQ_INT(lines, 20);                                          /* not 800 */
    CHECK_EQ_INT(sum + (uint32_t)starts + r.unlogged, r.toggles);     /* every start counted once */
    /* the line at 60 s says how many were skipped: starts at 1.5 .. 58.5 s */
    busy_log_t q = {0};
    step(&q, true, 0, &n); step(&q, false, 1000, &n);
    for (uint32_t t = 1500; t < 60000; t += 1500) {
        CHECK_EQ_INT(step(&q, true, t, &n), BUSY_LOG_NONE);
        CHECK_EQ_INT(step(&q, false, t + 1000, &n), BUSY_LOG_NONE);
    }
    CHECK_EQ_INT(step(&q, true, 60000, &n), BUSY_LOG_START); CHECK_EQ_INT(n, 39);
    CHECK_EQ_INT(step(&q, false, 61000, &n), BUSY_LOG_END); CHECK_EQ_INT(n, 1000);
    /* 59 999 ms after a logged start: not yet */
    CHECK_EQ_INT(step(&q, true, 119999, &n), BUSY_LOG_NONE);
    CHECK_EQ_INT(step(&q, false, 120000, &n), BUSY_LOG_NONE);
    CHECK_EQ_INT(step(&q, true, 120000, &n), BUSY_LOG_START); CHECK_EQ_INT(n, 1);

    /* an unlogged period that lasts: its end is logged (BUSY_LOG_LONG_MS) */
    busy_log_t l = {0};
    step(&l, true, 0, &n); step(&l, false, 100, &n);
    CHECK_EQ_INT(step(&l, true, 1000, &n), BUSY_LOG_NONE);
    CHECK_EQ_INT(step(&l, false, 1000 + BUSY_LOG_LONG_MS - 1, &n), BUSY_LOG_NONE);
    CHECK_EQ_INT(step(&l, true, 7000, &n), BUSY_LOG_NONE);
    CHECK_EQ_INT(step(&l, false, 7000 + BUSY_LOG_LONG_MS, &n), BUSY_LOG_END);
    CHECK_EQ_INT(n, BUSY_LOG_LONG_MS);
    CHECK(!l.logged);                                                 /* the caller says "start not logged" */

    /* the millisecond clock wraps (49.7 days) */
    busy_log_t w = {0};
    uint32_t t0 = 0xFFFFFFFFu - 30000u;
    CHECK_EQ_INT(step(&w, true, t0, &n), BUSY_LOG_START);
    CHECK_EQ_INT(step(&w, false, t0 + 1000, &n), BUSY_LOG_END); CHECK_EQ_INT(n, 1000);
    CHECK_EQ_INT(step(&w, true, t0 + 59999, &n), BUSY_LOG_NONE);      /* across the wrap, < 60 s */
    step(&w, false, t0 + 60500, &n);
    CHECK_EQ_INT(step(&w, true, t0 + 60000 + 1000, &n), BUSY_LOG_START);   /* >= 60 s across the wrap */
    CHECK_EQ_INT(n, 1);
    CHECK_EQ_INT(step(&w, false, t0 + 70000, &n), BUSY_LOG_END); CHECK_EQ_INT(n, 9000);
    CHECK_EQ_INT(w.toggles, 3);
    UTEST_MAIN_END();
}
