/* SPDX-License-Identifier: Apache-2.0 */
#ifndef USBNIC_RX_HOLD_H
#define USBNIC_RX_HOLD_H

#include <stdbool.h>
#include "lwip/pbuf.h"

/* Received TCP data an app has not taken yet (HTTP, raw TCP services) is
 * held as the buffers it came in: from the small pool every received
 * packet needs (PBUF_POOL_SIZE). Held without a bound, a peer sending
 * tiny segments while the app waits for something only the network can
 * bring (an ACK that frees send space) would pin the whole pool, and then
 * not even that ACK could be received: the device stops receiving.
 *
 * rx_hold_add() takes segment p for a connection that holds *held:
 *  - nothing held: p is held;
 *  - p fits in the room left behind the last held buffer: copied there and
 *    freed (tiny segments then share one buffer);
 *  - fewer than RX_HOLD_PBUFS_MAX buffers held and at least
 *    RX_HOLD_POOL_RESERVE pool buffers free: chained;
 *  - else false: the caller returns ERR_MEM, lwIP keeps p (one per
 *    connection) and offers it again later, and drops further data from
 *    that peer until then (the peer sends it again). */
#define RX_HOLD_PBUFS_MAX    3
#define RX_HOLD_POOL_RESERVE 3

bool rx_hold_add(struct pbuf **held, struct pbuf *p);
int rx_hold_pool_free(void);         /* pool buffers free now (lwIP stats) */

#endif
