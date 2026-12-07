/* SPDX-License-Identifier: Apache-2.0 */
#include "can_view.h"

#include <string.h>

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

void can_view_reset(can_view_t *v) {
    v->len = CAN_VIEW_HEAD;
    v->count = 0;
    memset(v->b, 0, CAN_VIEW_HEAD);
    v->b[0] = CAN_VIEW_T_FRAMES;
}

void can_view_flag(can_view_t *v, uint8_t flags) { v->b[1] |= flags; }

bool can_view_add(can_view_t *v, const can_frame_t *f, uint32_t now_ms) {
    bool rtr = f->flags & CAN_RTR;
    uint8_t dlc = f->dlc > 8 ? 8 : f->dlc;
    size_t n = 9u + (rtr ? 0u : dlc);
    if (v->len + n > CAN_VIEW_BUF) return false;
    uint32_t hi = (uint32_t)(f->t_us >> 32), lo = (uint32_t)f->t_us;
    if (!v->count) {
        v->first_t = f->t_us;
        v->first_ms = now_ms;
        put32(v->b + 4, hi);
    } else {
        uint32_t hi0 = (uint32_t)(v->first_t >> 32), lo0 = (uint32_t)v->first_t;
        if (f->t_us < v->first_t) return false;
        if (!(hi == hi0 || (hi == hi0 + 1 && lo < lo0))) return false;
    }
    uint8_t *p = v->b + v->len;
    uint32_t idf = (f->id & 0x1FFFFFFFu) | (rtr ? CAN_VIEW_ID_RTR : 0) |
                   ((f->flags & CAN_EXT) ? CAN_VIEW_ID_EXT : 0) | ((f->flags & CAN_TXD) ? CAN_VIEW_ID_TX : 0);
    put32(p, lo);
    put32(p + 4, idf);
    p[8] = dlc;
    if (!rtr) memcpy(p + 9, f->data, dlc);
    v->len = (uint16_t)(v->len + n);
    v->count++;
    v->b[2] = (uint8_t)v->count;
    v->b[3] = (uint8_t)(v->count >> 8);
    return true;
}
