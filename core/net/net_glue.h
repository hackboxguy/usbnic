/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NET_GLUE_H
#define NET_GLUE_H
#include "lwip/netif.h"
extern struct netif g_netif;
void net_glue_init(void);   /* netif_add, default, up */
void net_glue_poll(void);   /* hand queued rx frames to lwIP */
uint32_t net_glue_rx_starved_ms(void);   /* receiving has failed for want of a buffer this long (0: no) */
void ncm_profile_init(void);
void ncm_profile_task(void);
extern int g_ncm_profile;
extern const char *g_ncm_profile_name;
#endif
