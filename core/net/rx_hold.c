/* SPDX-License-Identifier: Apache-2.0 */
#include "rx_hold.h"

#include <string.h>

#include "lwip/memp.h"
#include "lwip/stats.h"

int rx_hold_pool_free(void) {
    const struct stats_mem *m = lwip_stats.memp[MEMP_PBUF_POOL];
    return (int)m->avail - (int)m->used;
}

#ifndef USBNIC_EXP_RX_HOLD_UNBOUNDED
/* room behind the data of a pool buffer: its block is the struct, then
 * PBUF_POOL_BUFSIZE bytes (pbuf.c pbuf_alloc, PBUF_POOL) */
static uint16_t tail_room(const struct pbuf *q) {
    if (pbuf_get_allocsrc(q) != PBUF_TYPE_ALLOC_SRC_MASK_STD_MEMP_PBUF_POOL || q->ref != 1)
        return 0;
    const uint8_t *end = (const uint8_t *)q + LWIP_MEM_ALIGN_SIZE(sizeof(struct pbuf))
                       + LWIP_MEM_ALIGN_SIZE(PBUF_POOL_BUFSIZE);
    const uint8_t *used = (const uint8_t *)q->payload + q->len;
    return used < end ? (uint16_t)(end - used) : 0;
}
#endif

bool rx_hold_add(struct pbuf **held, struct pbuf *p) {
#ifdef USBNIC_EXP_RX_HOLD_UNBOUNDED          /* exp: the behaviour before the bound */
    if (*held) pbuf_cat(*held, p); else *held = p;
    return true;
#else
    if (!*held) { *held = p; return true; }
    struct pbuf *last = *held;
    while (last->next) last = last->next;
    if (p->tot_len <= tail_room(last)) {
        pbuf_copy_partial(p, (uint8_t *)last->payload + last->len, p->tot_len, 0);
        uint16_t n = p->tot_len;
        last->len += n;
        for (struct pbuf *q = *held; q; q = q->next) q->tot_len += n;
        pbuf_free(p);
        return true;
    }
    if (pbuf_clen(*held) < RX_HOLD_PBUFS_MAX && rx_hold_pool_free() >= RX_HOLD_POOL_RESERVE) {
        pbuf_cat(*held, p);
        return true;
    }
    return false;
#endif
}
