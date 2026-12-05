/* SPDX-License-Identifier: Apache-2.0 */
#ifndef LOGRING_H
#define LOGRING_H
#include <stddef.h>
#include <stdint.h>

#define LOGRING_SIZE 8192

void logring_init(void);
/* One line per event: "[   12.345] text\n" to UART and the ring buffer. */
void probe_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(...) probe_log(__VA_ARGS__)
/* Bytes ever written (wraps at 4 GB); changes whenever a line is logged.
 * Positions below are absolute byte numbers in that stream; the ring holds
 * [total - used, total). */
uint32_t logring_total(void);
size_t logring_used(void);
/* Copy from absolute position pos; stops at the end of the log or at bytes
 * already overwritten (returns fewer than len then). */
size_t logring_read(uint32_t pos, char *dst, size_t len);

#endif
