/* SPDX-License-Identifier: Apache-2.0 */
#include "logring.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"

static char ring[LOGRING_SIZE];
static size_t head;         /* next write position */
static size_t used;         /* bytes valid, <= LOGRING_SIZE */
static unsigned long total; /* bytes ever written */

unsigned long logring_total(void) { return total; }

void logring_init(void) {
#if PROBE_UART_LOG
    stdio_uart_init();      /* UART0 on GP0 (TX) / GP1 (RX), 115200 8N1 */
#endif
    head = used = 0;
}

static void ring_put(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        ring[head] = s[i];
        head = (head + 1) % LOGRING_SIZE;
        total++;
    }
    used = (used + n > LOGRING_SIZE) ? LOGRING_SIZE : used + n;
}

void probe_log(const char *fmt, ...) {
    char line[160];
    uint32_t ms = to_ms_since_boot(get_absolute_time());
    int n = snprintf(line, sizeof line, "[%6lu.%03lu] ",
                     (unsigned long)(ms / 1000), (unsigned long)(ms % 1000));
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(line + n, sizeof line - n - 1, fmt, ap);
    va_end(ap);
    if (m < 0) m = 0;
    size_t len = (size_t)n + (size_t)m;
    if (len > sizeof line - 2) len = sizeof line - 2;
    line[len++] = '\n';
    line[len] = 0;
#if PROBE_UART_LOG
    fputs(line, stdout);   /* blocks ~7 ms per line at 115200: off by default */
#endif
    ring_put(line, len);
}

size_t logring_copy(char *dst, size_t max) {
    size_t n = used < max ? used : max;
    size_t start = (head + LOGRING_SIZE - n) % LOGRING_SIZE;
    for (size_t i = 0; i < n; i++) dst[i] = ring[(start + i) % LOGRING_SIZE];
    return n;
}
