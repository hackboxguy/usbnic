/* SPDX-License-Identifier: Apache-2.0 */
#ifndef LOGRING_H
#define LOGRING_H
#include <stddef.h>
#include <stdint.h>

#define LOGRING_SIZE 8192

void logring_init(void);
/* One line per event: "[   12.345] text\n" to UART and the ring buffer.
 * Main loop only (not from interrupt handlers, not from core 1): the ring
 * has no lock, and the flight recorder copies it while interrupts run
 * between flash pages. Interrupt code records events in its own queue and
 * logs them from the main loop (see usbtrace.c). A call from an interrupt
 * is dropped and counted (/api/info log_irq_drops; hosttest expects 0). */
void probe_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(...) probe_log(__VA_ARGS__)
/* Bytes ever written (wraps at 4 GB); changes whenever a line is logged.
 * Positions below are absolute byte numbers in that stream; the ring holds
 * [total - used, total). */
uint32_t logring_total(void);
extern volatile uint32_t g_log_irq_drops;
size_t logring_used(void);
/* Copy from absolute position pos; stops at the end of the log or at bytes
 * already overwritten (returns fewer than len then). */
size_t logring_read(uint32_t pos, char *dst, size_t len);
/* The bytes from absolute position pos as they lie in the ring: a pointer
 * and how many follow without a wrap (*len), or NULL if pos is not in the
 * ring (overwritten, or not written yet). Valid until the next LOG(). */
const char *logring_span(uint32_t pos, size_t *len);

#endif
