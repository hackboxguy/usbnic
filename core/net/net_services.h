/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NET_SERVICES_H
#define NET_SERVICES_H
void net_services_init(void);  /* DHCP server, own-name DNS, mDNS */
void net_services_task(void);  /* lease watch, logging */
void net_services_usb_reset(void);
#endif
