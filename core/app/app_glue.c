/* SPDX-License-Identifier: Apache-2.0 */
/* Calls into the app (usbnic_app) and tracks the network state for on_net(). */
#include "core_api.h"
#include "logring.h"
#include "stats.h"
#include "tusb.h"
#include "usbnic/app.h"

extern bool ncm_data_alt_active(void);

static usbnic_net_state_t net_state = USBNIC_NET_DOWN;
static bool busy;
static const char *const names[] = {"DOWN", "USB_MOUNTED", "LINK_UP", "LEASED"};

usbnic_net_state_t usbnic_net_state(void) { return net_state; }

void usbnic_set_busy(bool b) {
    if (b != busy) LOG("app: %s", b ? "busy (no flash writes)" : "idle");
    busy = b;
}

bool usbnic_app_busy(void) { return busy; }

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
        if (s < USBNIC_NET_LINK_UP && net_state >= USBNIC_NET_LINK_UP) action_net_down();
        net_state = s;
        if (usbnic_app.on_net) usbnic_app.on_net(s);
    }
    if (usbnic_app.task) usbnic_app.task();
    action_task();
}

void app_glue_shutdown(void) {
    action_net_down();
    if (usbnic_app.shutdown) usbnic_app.shutdown();
}
