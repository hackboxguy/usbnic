/* SPDX-License-Identifier: Apache-2.0 */
/* Experiment only: see exp_split.h. Empty without USBNIC_EXP_INFOSPLIT. */
#include "exp_split.h"

#ifdef USBNIC_EXP_INFOSPLIT
#include <string.h>

exp_split_t g_xs, g_xs_last;
uint32_t g_xs_t0;
bool g_xs_info;

void exp_split_begin(void) {
    uint32_t n = g_xs.n, other = g_xs.other_max_us;
    memset(&g_xs, 0, sizeof g_xs);
    g_xs.n = n;
    g_xs.other_max_us = other;
    g_xs_info = false;
    g_xs_t0 = port_time_us();
}

void exp_split_end(void) {
    uint32_t us = port_time_us() - g_xs_t0;
    if (!g_xs_info) {
        if (us > g_xs.other_max_us) g_xs.other_max_us = us;
        return;
    }
    g_xs.pass_us = us;
    g_xs.n++;
    g_xs_last = g_xs;
}
#endif
