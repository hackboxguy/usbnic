/* SPDX-License-Identifier: Apache-2.0 */
/* Single-producer single-consumer frame ring between the two cores: one
 * side only pushes, the other only pops. No locks; the head and tail are
 * 32-bit counters published with release stores and read with acquire
 * loads, so a frame's bytes are visible before its slot is. Pure logic:
 * shared by the firmware and the unit tests. */
#ifndef CAN_RING_H
#define CAN_RING_H

#include <stdbool.h>
#include <stdint.h>

#include "can_frame.h"

#define CAN_RING_SIZE 256u                /* frames; a power of two */

typedef struct {
    can_frame_t f[CAN_RING_SIZE];
    uint32_t head;                        /* written by the producer only */
    uint32_t tail;                        /* written by the consumer only */
    uint32_t full;                        /* pushes refused because the ring was full (producer) */
    uint32_t max_used;                    /* high-water mark (producer) */
} can_ring_t;

static inline void can_ring_init(can_ring_t *r) {
    r->head = r->tail = r->full = r->max_used = 0;
}

/* producer: false (and full++) when the ring is full */
static inline bool can_ring_push(can_ring_t *r, const can_frame_t *f) {
    uint32_t h = r->head;                                  /* own counter */
    uint32_t t = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    uint32_t used = h - t;
    if (used >= CAN_RING_SIZE) { r->full++; return false; }
    r->f[h & (CAN_RING_SIZE - 1)] = *f;
    __atomic_store_n(&r->head, h + 1, __ATOMIC_RELEASE);
    if (used + 1 > r->max_used) r->max_used = used + 1;
    return true;
}

/* producer: push only while fewer than limit frames are in the ring (the
 * view's TX echoes: they may never take the room a received frame needs).
 * false when at or above limit; neither full nor max_used counts it then. */
static inline bool can_ring_push_below(can_ring_t *r, const can_frame_t *f, uint32_t limit) {
    uint32_t h = r->head;
    uint32_t used = h - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    if (used >= limit || used >= CAN_RING_SIZE) return false;
    r->f[h & (CAN_RING_SIZE - 1)] = *f;
    __atomic_store_n(&r->head, h + 1, __ATOMIC_RELEASE);
    if (used + 1 > r->max_used) r->max_used = used + 1;
    return true;
}

/* consumer: the oldest frame without removing it, or NULL */
static inline const can_frame_t *can_ring_peek(can_ring_t *r) {
    uint32_t t = r->tail;
    if (__atomic_load_n(&r->head, __ATOMIC_ACQUIRE) == t) return 0;
    return &r->f[t & (CAN_RING_SIZE - 1)];
}

/* consumer: drop the frame can_ring_peek() returned */
static inline void can_ring_drop(can_ring_t *r) {
    __atomic_store_n(&r->tail, r->tail + 1, __ATOMIC_RELEASE);
}

/* either side: frames in the ring now (a snapshot) */
static inline uint32_t can_ring_count(can_ring_t *r) {
    return __atomic_load_n(&r->head, __ATOMIC_ACQUIRE) - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
}

#endif
