/* SPDX-License-Identifier: Apache-2.0 */
/* core/net/rx_hold.c against lwIP's own pbuf and pool code, built with the
 * firmware's lwipopts.h: packing into the room behind the last held
 * buffer (the arithmetic a later lwIP could change under us), the
 * 3-buffer limit, the pool reserve, tot_len along a chain, and buffers
 * that must not be packed into (not from the pool, shared). */
#include <string.h>

#include "lwip/mem.h"
#include "lwip/memp.h"
#include "lwip/pbuf.h"
#include "lwip/stats.h"
#include "rx_hold.h"
#include "utest.h"

#define HDR 54                          /* Ethernet + IPv4 + TCP, as tcp_input leaves it */
#define BUFSZ LWIP_MEM_ALIGN_SIZE(PBUF_POOL_BUFSIZE)

/* a received segment as the TCP callback gets it: a pool buffer for the
 * whole frame (net_glue.c), the headers removed, payload bytes = fill */
static struct pbuf *seg(uint16_t payload, uint8_t fill) {
    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)(HDR + payload), PBUF_POOL);
    if (!p) return NULL;
    memset(p->payload, 0xEE, HDR);
    memset((uint8_t *)p->payload + HDR, fill, payload);
    pbuf_remove_header(p, HDR);
    return p;
}

/* the held data equals n bytes: a bytes of fa, then b bytes of fb */
static int content_is(struct pbuf *h, uint16_t a, uint8_t fa, uint16_t b, uint8_t fb) {
    static uint8_t buf[4 * PBUF_POOL_BUFSIZE];
    if (h->tot_len != a + b) return 0;
    pbuf_copy_partial(h, buf, h->tot_len, 0);
    for (int i = 0; i < a; i++) if (buf[i] != fa) return 0;
    for (int i = 0; i < b; i++) if (buf[a + i] != fb) return 0;
    return 1;
}

/* every pbuf in the chain has tot_len = its len + the rest */
static int tot_len_ok(struct pbuf *h) {
    for (struct pbuf *q = h; q; q = q->next)
        if (q->tot_len != q->len + (q->next ? q->next->tot_len : 0)) return 0;
    return 1;
}

static int pool_used(void) { return lwip_stats.memp[MEMP_PBUF_POOL]->used; }

int main(void) {
    mem_init();
    memp_init();
    const int pool = PBUF_POOL_SIZE;
    CHECK_EQ_INT(rx_hold_pool_free(), pool);

    /* nothing held: the segment is held as it is */
    struct pbuf *held = NULL, *p = seg(10, 'a');
    CHECK(rx_hold_add(&held, p));
    CHECK(held == p);
    CHECK_EQ_INT(pool_used(), 1);

    /* a small one is packed behind it, its buffer freed */
    p = seg(20, 'b');
    CHECK_EQ_INT(pool_used(), 2);
    CHECK(rx_hold_add(&held, p));
    CHECK_EQ_INT(pbuf_clen(held), 1);
    CHECK_EQ_INT(pool_used(), 1);
    CHECK(content_is(held, 10, 'a', 20, 'b'));

    /* the room behind it is exactly what the pool buffer has left:
     * the frame used HDR + 10 bytes, then 20 were packed */
    uint16_t room = (uint16_t)(BUFSZ - HDR - 10 - 20);
    p = seg(room + 1, 'c');                     /* one byte too many: chained */
    CHECK(p != NULL);
    CHECK(rx_hold_add(&held, p));
    CHECK_EQ_INT(pbuf_clen(held), 2);
    CHECK(tot_len_ok(held));
    pbuf_free(held);
    held = NULL;
    CHECK_EQ_INT(pool_used(), 0);

    held = seg(10, 'a');
    CHECK(rx_hold_add(&held, seg(20, 'b')));
    p = seg(room, 'c');                         /* exactly the room: packed */
    CHECK(rx_hold_add(&held, p));
    CHECK_EQ_INT(pbuf_clen(held), 1);
    CHECK_EQ_INT(held->len, 30 + room);
    CHECK_EQ_INT(((uint8_t *)held->payload)[30 + room - 1], 'c');
    CHECK_EQ_INT(pool_used(), 1);
    pbuf_free(held);
    held = NULL;

    /* packing into the last buffer of a chain updates tot_len all along */
    held = seg(1400, 'a');
    CHECK(rx_hold_add(&held, seg(1400, 'b')));  /* does not fit: chained */
    CHECK_EQ_INT(pbuf_clen(held), 2);
    CHECK(rx_hold_add(&held, seg(5, 'c')));     /* fits behind the second */
    CHECK_EQ_INT(pbuf_clen(held), 2);
    CHECK_EQ_INT(held->tot_len, 2805);
    CHECK(tot_len_ok(held));
    CHECK_EQ_INT(pool_used(), 2);

    /* the 3-buffer limit */
    CHECK(rx_hold_add(&held, seg(1400, 'd')));
    CHECK_EQ_INT(pbuf_clen(held), 3);
    p = seg(1400, 'e');
    CHECK(!rx_hold_add(&held, p));              /* refused: the caller returns ERR_MEM */
    CHECK_EQ_INT(pbuf_clen(held), 3);
    CHECK(held->tot_len == 4205);
    pbuf_free(p);                               /* (lwIP would keep it) */
    pbuf_free(held);
    held = NULL;
    CHECK_EQ_INT(pool_used(), 0);

    /* the pool reserve: with fewer than RX_HOLD_POOL_RESERVE buffers free,
     * a second buffer is not held */
    held = seg(1400, 'a');
    struct pbuf *other[PBUF_POOL_SIZE];
    int n = 0;
    while (rx_hold_pool_free() > RX_HOLD_POOL_RESERVE) other[n++] = seg(0, 0);
    p = seg(1400, 'b');                         /* now RESERVE - 1 free */
    CHECK_EQ_INT(rx_hold_pool_free(), RX_HOLD_POOL_RESERVE - 1);
    CHECK(!rx_hold_add(&held, p));
    CHECK(rx_hold_add(&held, seg(4, 'c')));     /* packing needs no buffer: still taken */
    CHECK_EQ_INT(pbuf_clen(held), 1);
    pbuf_free(p);
    pbuf_free(other[--n]);                      /* RESERVE free again */
    CHECK(rx_hold_add(&held, seg(1400, 'd')));
    CHECK_EQ_INT(pbuf_clen(held), 2);
    while (n) pbuf_free(other[--n]);
    pbuf_free(held);
    held = NULL;
    CHECK_EQ_INT(pool_used(), 0);

    /* not packed into: a buffer from the heap, a shared buffer */
    held = pbuf_alloc(PBUF_RAW, 10, PBUF_RAM);
    memset(held->payload, 'a', 10);
    CHECK(rx_hold_add(&held, seg(4, 'b')));
    CHECK_EQ_INT(pbuf_clen(held), 2);
    CHECK(content_is(held, 10, 'a', 4, 'b'));
    pbuf_free(held);

    held = seg(10, 'a');
    pbuf_ref(held);                             /* someone else holds it too */
    CHECK(rx_hold_add(&held, seg(4, 'b')));
    CHECK_EQ_INT(pbuf_clen(held), 2);
    CHECK_EQ_INT(held->len, 10);                /* untouched */
    pbuf_free(held);                            /* our reference: the chain */
    CHECK_EQ_INT(held->ref, 1);
    pbuf_free(held);                            /* the other one */
    CHECK_EQ_INT(pool_used(), 0);

    UTEST_MAIN_END();
}
