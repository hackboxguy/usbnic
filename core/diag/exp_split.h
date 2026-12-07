/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EXP_SPLIT_H
#define EXP_SPLIT_H
/* Experiment only (USBNIC_EXP_INFOSPLIT, `make exp ... EXP_DEFS="USBNIC_EXP_INFOSPLIT=1"`):
 * where the time of the main-loop pass that serves GET /api/info goes.
 * Loop part 2 (net_glue_poll) is timed from its entry; marks along the
 * request path record microseconds since then. When a pass served
 * /api/info, its marks are kept and the next /api/info reports them
 * ("exp_info_split"), so one curl after another shows the previous one's
 * split. Without the switch every macro is empty. */
#include <stdbool.h>
#include <stdint.h>

enum {
    XS_RECV,      /* on_recv of the request's last segment */
    XS_HEAD,      /* head complete, before parse */
    XS_HPARSE,    /* http_parse_head() done */
    XS_HOST,      /* Host header read and checked */
    XS_PARSED,    /* parsed, Host checked, before the route */
    XS_ALLOC,     /* get_info: buffer allocated */
    XS_CORE,      /* info_core() done */
    XS_APP,       /* the app's info_json() done */
    XS_QUEUED,    /* response set (usbnic_resp_owned) */
    XS_WRITTEN,   /* send_more: tcp_write loop done, before tcp_output */
    XS_OUTPUT,    /* tcp_output() returned */
    XS_FREED,     /* response_queued: body freed */
    XS_N
};

typedef struct {
    uint32_t mark[XS_N];
    uint32_t pass_us;        /* the whole net_glue_poll() call */
    uint32_t frames;         /* frames handed to lwIP in that pass */
    uint32_t link_n;         /* linkoutput calls */
    uint32_t link_us;        /* time inside linkoutput */
    uint32_t link_max_us;    /* longest single linkoutput */
    uint32_t link_spins;     /* tud_task() calls while waiting for the NTB */
    uint32_t link_queued;    /* frames queued after the 5 ms spin */
    uint32_t n;              /* /api/info passes seen */
    uint32_t other_max_us;   /* longest part-2 pass that served no /api/info */
} exp_split_t;

#ifdef USBNIC_EXP_INFOSPLIT
#include "usbnic/port.h"
extern exp_split_t g_xs, g_xs_last;
extern uint32_t g_xs_t0;
extern bool g_xs_info;
#define XS_PASS_BEGIN() exp_split_begin()
#define XS_PASS_END()   exp_split_end()
#define XS_MARK(i)      (g_xs.mark[i] = port_time_us() - g_xs_t0)
#define XS_INFO()       (g_xs_info = true)
#define XS_ADD(f, v)    (g_xs.f += (v))
#define XS_MAX(f, v)    do { uint32_t _v = (v); if (_v > g_xs.f) g_xs.f = _v; } while (0)
void exp_split_begin(void);
void exp_split_end(void);
#else
#define XS_PASS_BEGIN() ((void)0)
#define XS_PASS_END()   ((void)0)
#define XS_MARK(i)      ((void)0)
#define XS_INFO()       ((void)0)
#define XS_ADD(f, v)    ((void)0)
#define XS_MAX(f, v)    ((void)0)
#endif

#endif
