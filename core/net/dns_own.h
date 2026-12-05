/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DNS_OWN_H
#define DNS_OWN_H
#include "lwip/err.h"
/* Authoritative-only DNS on UDP 53. Answers A for <hostname>.usb and
 * the app alias (<app>.usb); REFUSED for everything else. Never forwards, never recurses. */
err_t dns_own_init(void);
#endif
