/* SPDX-License-Identifier: Apache-2.0 */
#ifndef LOGRING_H
#define LOGRING_H
#include <stddef.h>

#define LOGRING_SIZE 16384

void logring_init(void);
/* One line per event: "[   12.345] text\n" to UART and the ring buffer. */
void probe_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(...) probe_log(__VA_ARGS__)
/* Copy the ring (oldest first) into dst; returns bytes written. */
size_t logring_copy(char *dst, size_t max);
/* Bytes ever written; changes whenever a line is logged. */
unsigned long logring_total(void);

#endif
