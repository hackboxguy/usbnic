/* SPDX-License-Identifier: Apache-2.0 */
/* A classic CAN frame as the CAN app passes it around. */
#ifndef CAN_FRAME_H
#define CAN_FRAME_H

#include <stdint.h>

#define CAN_EXT 0x01            /* 29-bit identifier */
#define CAN_RTR 0x02            /* remote frame: no data bytes */
#define CAN_TXD 0x04            /* sent by us, confirmed by the controller (the view's echo; never to slcan) */

typedef struct {
    uint64_t t_us;              /* receive time, or for CAN_TXD the time the controller was seen done
                                 * (port_time_us64()); 0 for a frame still to send */
    uint32_t id;                /* 11 or 29 bits */
    uint8_t dlc;                /* 0..8 */
    uint8_t flags;              /* CAN_EXT, CAN_RTR */
    uint8_t data[8];
} can_frame_t;

#endif
