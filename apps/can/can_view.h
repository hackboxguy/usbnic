/* SPDX-License-Identifier: Apache-2.0 */
/* The CAN view's wire format (WebSocket channel can.frames, binary): frames
 * packed into batches. Pure logic, shared by the firmware and the unit test.
 *
 *   header, 8 bytes:  u8 type (1 = frames), u8 flags, u16 count, u32 t_hi
 *   per frame:        u32 t_lo, u32 id_flags, u8 dlc, data[dlc] (none for RTR)
 *
 * Little endian. id_flags: identifier in bits 0-28, bit 29 RTR, bit 30
 * extended (29-bit), bit 31 sent by us (a TX echo, confirmed by the
 * controller). Time in microseconds since boot: the high 32 bits are t_hi,
 * or t_hi + 1 for a frame whose t_lo is below the batch's first t_lo (the
 * low half wrapped inside the batch). flags: CAN_VIEW_F_LOST, frames were
 * dropped for the view before this batch; CAN_VIEW_F_ECHO_LOST, TX echoes
 * were. A batch is at most CAN_VIEW_BUF bytes. */
#ifndef CAN_VIEW_H
#define CAN_VIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "can_frame.h"

#define CAN_VIEW_BUF         1400u     /* one batch; + the channel tag and frame head: one TCP segment */
#define CAN_VIEW_HEAD        8u
#define CAN_VIEW_FRAME_MAX   17u       /* 9 + 8 data bytes */
#define CAN_VIEW_T_FRAMES    1
#define CAN_VIEW_F_LOST      0x01
#define CAN_VIEW_F_ECHO_LOST 0x02
#define CAN_VIEW_ID_RTR      (1u << 29)
#define CAN_VIEW_ID_EXT      (1u << 30)
#define CAN_VIEW_ID_TX       (1u << 31)

typedef struct {
    uint8_t b[CAN_VIEW_BUF];
    uint16_t len, count;
    uint64_t first_t;                  /* the first frame's time */
    uint32_t first_ms;                 /* when the first frame was added (the 20 ms rule) */
} can_view_t;

/* empty the batch */
void can_view_reset(can_view_t *v);
/* append f: false if it does not fit or its time cannot be written relative
 * to this batch (older than the first frame, or 2^32 us later): send the
 * batch, reset, and add it again */
bool can_view_add(can_view_t *v, const can_frame_t *f, uint32_t now_ms);
/* mark the batch (CAN_VIEW_F_*) */
void can_view_flag(can_view_t *v, uint8_t flags);

#endif
