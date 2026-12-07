/* SPDX-License-Identifier: Apache-2.0 */
/* Calls into the app (usbnic_app) and tracks the network state for on_net(). */
#include "busy_log.h"
#include "core_api.h"
#include "logring.h"
#include "stats.h"
#include "tcp_service.h"
#include "ws_server.h"
#include "tusb.h"
#include "usbnic/app.h"
#include "usbnic/port.h"

extern bool ncm_data_alt_active(void);

static usbnic_net_state_t net_state = USBNIC_NET_DOWN;
static bool busy;
static bool quiet_wanted;
static const char *const names[] = {"DOWN", "USB_MOUNTED", "LINK_UP", "LEASED"};

usbnic_net_state_t usbnic_net_state(void) { return net_state; }

static busy_log_t busy_log;              /* what of it gets logged: busy_log.h */

void usbnic_set_busy(bool b) {
    uint32_t n;
    switch (busy_log_step(&busy_log, b, port_time_ms(), &n)) {
    case BUSY_LOG_START:
        if (n) LOG("app: busy (no flash writes); %lu busy periods not logged since the last line", (unsigned long)n);
        else LOG("app: busy (no flash writes)");
        break;
    case BUSY_LOG_END:
        LOG("app: idle after %lu ms busy%s", (unsigned long)n, busy_log.logged ? "" : " (start not logged)");
        break;
    default:
        break;
    }
    busy = b;
}

bool usbnic_app_busy(void) { return busy; }
uint32_t usbnic_busy_toggles(void) { return busy_log.toggles; }

/* not logged: it may change every few seconds, and a growing log schedules
 * recorder writes */
void usbnic_set_quiet_wanted(bool q) { quiet_wanted = q; }
bool usbnic_quiet_wanted(void) { return quiet_wanted; }

/* The one place for the job/link policy (usbnic/app.h): until phase 7,
 * leaving LINK_UP or above cancels the running job. */
static void jobs_on_net(usbnic_net_state_t from, usbnic_net_state_t to) {
    if (from >= USBNIC_NET_LINK_UP && to < USBNIC_NET_LINK_UP) {
        action_abort_job("USB link down");
        tcp_services_net_down();                    /* raw TCP connections too (services stay on) */
        ws_net_down();                              /* and the WebSocket stream (unmount, suspend, link) */
    }
}

static usbnic_net_state_t compute(void) {
    if (!tud_mounted() || tud_suspended()) return USBNIC_NET_DOWN;
    if (!ncm_data_alt_active()) return USBNIC_NET_USB_MOUNTED;
    if (!g_stats.lease_active) return USBNIC_NET_LINK_UP;
    return USBNIC_NET_LEASED;
}

void app_glue_init(void) {
    core_api_init();
    if (usbnic_app.init) usbnic_app.init();
    core_api_listen();
    LOG("app: %s up, api %d", usbnic_app.name, USBNIC_API_VERSION);
}

void app_glue_task(void) {
    usbnic_net_state_t s = compute();
    if (s != net_state) {
        LOG("app: net %s -> %s", names[net_state], names[s]);
        jobs_on_net(net_state, s);
        net_state = s;
        if (usbnic_app.on_net) usbnic_app.on_net(s);
    }
    if (usbnic_app.task) usbnic_app.task();
    action_task();
}

void app_glue_shutdown(void) {
    action_abort_job("rebooting");
    if (usbnic_app.shutdown) usbnic_app.shutdown();
}
