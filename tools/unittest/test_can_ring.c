/* SPDX-License-Identifier: Apache-2.0 */
/* apps/can/can_ring.h: the cross-core frame ring, single-threaded and with
 * a producer and a consumer thread (run under ThreadSanitizer-free ASan:
 * the check is that every frame arrives once, in order). */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "can_ring.h"
#include "utest.h"

static can_ring_t R;
#define N_THREAD 2000000u

static void *producer(void *arg) {
    (void)arg;
    can_frame_t f = {0};
    for (uint32_t i = 0; i < N_THREAD;) {
        f.id = i;
        memcpy(f.data, &i, 4);
        f.t_us = (uint64_t)i * 3;
        if (can_ring_push(&R, &f)) i++;
    }
    return NULL;
}

int main(void) {
    can_ring_init(&R);
    can_frame_t f = {0};
    CHECK(can_ring_peek(&R) == NULL);
    for (uint32_t i = 0; i < CAN_RING_SIZE; i++) { f.id = i; CHECK(can_ring_push(&R, &f)); }
    CHECK_EQ_INT(can_ring_count(&R), CAN_RING_SIZE);
    f.id = 999;
    CHECK(!can_ring_push(&R, &f));
    CHECK_EQ_INT(R.full, 1);
    CHECK_EQ_INT(R.max_used, CAN_RING_SIZE);
    for (uint32_t i = 0; i < CAN_RING_SIZE; i++) {
        const can_frame_t *p = can_ring_peek(&R);
        CHECK(p && p->id == i);
        can_ring_drop(&R);
    }
    CHECK(can_ring_peek(&R) == NULL);

    /* the counters wrap at 2^32 */
    can_ring_init(&R);
    R.head = R.tail = 0xFFFFFFF0u;
    for (uint32_t i = 0; i < 40; i++) { f.id = i; CHECK(can_ring_push(&R, &f)); }
    CHECK_EQ_INT(can_ring_count(&R), 40);
    for (uint32_t i = 0; i < 40; i++) {
        const can_frame_t *p = can_ring_peek(&R);
        CHECK(p && p->id == i);
        can_ring_drop(&R);
    }
    CHECK_EQ_INT(can_ring_count(&R), 0);

    /* the view's TX echoes: pushed only below a limit, never counted as
     * full, and never in the room a received frame still has */
    const uint32_t LIM = CAN_RING_SIZE * 3 / 4;
    can_ring_init(&R);
    R.head = R.tail = 0xFFFFFF80u;                  /* across the wrap */
    uint32_t echoes = 0;
    for (uint32_t i = 0; i < CAN_RING_SIZE; i++) { f.id = i; echoes += can_ring_push_below(&R, &f, LIM); }
    CHECK_EQ_INT(echoes, LIM);
    CHECK_EQ_INT(can_ring_count(&R), LIM);
    CHECK_EQ_INT(R.full, 0);
    for (uint32_t i = 0; i < CAN_RING_SIZE - LIM; i++) { f.id = 1000 + i; CHECK(can_ring_push(&R, &f)); }
    CHECK(!can_ring_push(&R, &f));                  /* now full: a received frame counts */
    CHECK_EQ_INT(R.full, 1);
    CHECK(!can_ring_push_below(&R, &f, CAN_RING_SIZE + 5));   /* a limit above the size: still bounded */
    CHECK_EQ_INT(R.full, 1);
    CHECK_EQ_INT(R.max_used, CAN_RING_SIZE);
    for (uint32_t i = 0; i < CAN_RING_SIZE; i++) {
        const can_frame_t *p = can_ring_peek(&R);
        CHECK(p && p->id == (i < LIM ? i : 1000 + i - LIM));
        can_ring_drop(&R);
    }
    can_ring_init(&R);
    for (uint32_t i = 0; i < LIM - 1; i++) CHECK(can_ring_push(&R, &f));
    CHECK(can_ring_push_below(&R, &f, LIM));        /* the last one below the limit */
    CHECK(!can_ring_push_below(&R, &f, LIM));
    CHECK_EQ_INT(R.max_used, LIM);

    /* two threads */
    can_ring_init(&R);
    pthread_t th;
    CHECK(pthread_create(&th, NULL, producer, NULL) == 0);
    uint32_t next = 0, bad = 0;
    while (next < N_THREAD) {
        const can_frame_t *p = can_ring_peek(&R);
        if (!p) continue;
        uint32_t d;
        memcpy(&d, p->data, 4);
        if (p->id != next || d != next || p->t_us != (uint64_t)next * 3) bad++;
        can_ring_drop(&R);
        next++;
    }
    pthread_join(th, NULL);
    CHECK_EQ_INT(bad, 0);
    CHECK_EQ_INT(next, N_THREAD);
    UTEST_MAIN_END();
}
