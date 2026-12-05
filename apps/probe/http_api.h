/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HTTP_API_H
#define HTTP_API_H
#include <stdint.h>
void http_api_init(void);
extern uint32_t g_bootsel_at_ms;  /* main loop reboots to BOOTSEL then */   /* httpd_init + SSI + custom files */
#endif
