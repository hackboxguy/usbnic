/* SPDX-License-Identifier: Apache-2.0 */
#include "stats.h"
#include <ctype.h>
#include <string.h>

probe_stats_t g_stats;

/* Store a foreign DNS name; anything outside [a-z0-9._-] becomes '?' so the
 * name is always safe to drop into JSON and HTML. */
void stats_dns_other(const char *name) {
    char *slot = g_stats.dns_other[g_stats.dns_other_head];
    size_t i = 0;
    for (; name[i] && i < sizeof g_stats.dns_other[0] - 1; i++) {
        char c = name[i];
        slot[i] = (isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_') ? c : '?';
    }
    slot[i] = 0;
    g_stats.dns_other_head = (g_stats.dns_other_head + 1) % 8;
}
