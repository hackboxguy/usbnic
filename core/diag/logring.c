/* SPDX-License-Identifier: Apache-2.0 */
#include "logring.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "usbnic/port.h"

static char ring[LOGRING_SIZE];
static size_t head;         /* next write position */
static size_t used;         /* bytes valid, <= LOGRING_SIZE */
static uint32_t total;      /* bytes ever written */

uint32_t logring_total(void) { return total; }
volatile uint32_t g_log_irq_drops;

void logring_init(void) { head = used = 0; }

static void ring_put(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        ring[head] = s[i];
        head = (head + 1) % LOGRING_SIZE;
        total++;
    }
    used = (used + n > LOGRING_SIZE) ? LOGRING_SIZE : used + n;
}

void probe_log(const char *fmt, ...) {
    if (port_in_interrupt()) { g_log_irq_drops++; return; }   /* main loop only: logring.h */
    char line[160];
    uint32_t ms = port_time_ms();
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
    port_console_write(line, len);
    ring_put(line, len);
}

size_t logring_used(void) { return used; }

size_t logring_read(uint32_t pos, char *dst, size_t len) {
    uint32_t oldest = total - (uint32_t)used;
    size_t n = 0;
    while (n < len && pos - oldest < used) {     /* pos in [oldest, total) */
        dst[n++] = ring[(head + LOGRING_SIZE - (size_t)(total - pos)) % LOGRING_SIZE];
        pos++;
    }
    return n;
}

const char *logring_span(uint32_t pos, size_t *len) {
    uint32_t oldest = total - (uint32_t)used;
    *len = 0;
    if (pos - oldest >= used) return NULL;       /* not in [oldest, total) */
    size_t at = (head + LOGRING_SIZE - (size_t)(total - pos)) % LOGRING_SIZE;
    size_t n = (size_t)(total - pos);
    if (n > LOGRING_SIZE - at) n = LOGRING_SIZE - at;   /* up to the end of the buffer */
    *len = n;
    return ring + at;
}
