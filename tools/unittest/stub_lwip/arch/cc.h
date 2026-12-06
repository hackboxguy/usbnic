/* SPDX-License-Identifier: Apache-2.0 */
/* lwIP arch header for host unit tests (pbuf, memp, mem, stats only) */
#ifndef USBNIC_TEST_ARCH_CC_H
#define USBNIC_TEST_ARCH_CC_H
#include <stdio.h>
#include <stdlib.h>
#define LWIP_PLATFORM_DIAG(x) do { printf x; } while (0)
#define LWIP_PLATFORM_ASSERT(x) do { fprintf(stderr, "lwIP assert: %s\n", x); abort(); } while (0)
#define LWIP_RAND() ((u32_t)rand())
#endif
