/* SPDX-License-Identifier: Apache-2.0 */
#include "busy_log.h"

busy_log_line_t busy_log_step(busy_log_t *s, bool busy, uint32_t now_ms, uint32_t *n) {
    *n = 0;
    if (busy == s->busy) return BUSY_LOG_NONE;
    s->busy = busy;
    if (busy) {
        s->toggles++;
        s->since_ms = now_ms;
        s->logged = !s->any || now_ms - s->last_ms >= BUSY_LOG_GAP_MS;
        if (!s->logged) { s->unlogged++; return BUSY_LOG_NONE; }
        s->any = true;
        s->last_ms = now_ms;
        *n = s->unlogged;
        s->unlogged = 0;
        return BUSY_LOG_START;
    }
    *n = now_ms - s->since_ms;
    return s->logged || *n >= BUSY_LOG_LONG_MS ? BUSY_LOG_END : BUSY_LOG_NONE;
}
