/* SPDX-License-Identifier: Apache-2.0 */
/* The firmware's lwIP options (pool size, PBUF_POOL_BUFSIZE: what
 * rx_hold.c's tail arithmetic depends on), minus what a host test of the
 * pbuf code cannot link. */
#include "../../../core/net/lwipopts.h"
#undef LWIP_HOOK_IP4_INPUT
#undef PBUF_POOL_FREE_OOSEQ
#define PBUF_POOL_FREE_OOSEQ 0        /* would call into tcp.c */
