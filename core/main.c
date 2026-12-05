/* SPDX-License-Identifier: Apache-2.0 */
/* usbnic core main loop: CDC-NCM USB network, DHCP, own-name DNS, mDNS,
 * HTTP (app), status LED, flight recorder, watchdog. */
#include "hardware/watchdog.h"
#include "lwip/init.h"
#include "lwip/timeouts.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include "blackbox.h"
#include "core_api.h"
#include "led.h"
#include "logring.h"
#include "net_glue.h"
#include "net_services.h"
#include "usbnic_config.h"
#include "stats.h"
#include "usbtrace.h"
#include "usbnic_version.h"

extern uint8_t g_usb_config_index_last;

void tud_mount_cb(void) {
    g_stats.usb_mounts++;
    g_stats.usb_config = (uint8_t)(g_usb_config_index_last + 1);
    LOG("usb: mounted, config %u (CDC-NCM)", g_stats.usb_config);
}

void tud_umount_cb(void) {
    LOG("usb: unmounted");
    g_stats.usb_config = 0;
    net_services_usb_reset();
}

void tud_suspend_cb(bool remote_wakeup_en) {
    (void)remote_wakeup_en;
    LOG("usb: suspend");
}

void tud_resume_cb(void) { LOG("usb: resume"); }

int main(void) {
    logring_init();
    probe_ids_init();
    blackbox_init();
    LOG("boot: session %lu, reset reason %s, fw %s %s", (unsigned long)g_bb_session,
        g_ids.reset_reason, PROBE_VARIANT_STR, USBNIC_VERSION);
    led_init();                         /* 0.9 s R/G/B self-test */

    ncm_profile_init();
    tusb_rhport_init_t dev_init = {.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_AUTO};
    tusb_init(BOARD_TUD_RHPORT, &dev_init);

    lwip_init();
    net_glue_init();
    net_services_init();
    app_glue_init();                    /* core routes, the app's init(), HTTP listen */

    LOG("probe %s up: uid %s host %s ip %s (host gets %s) mac %02x:%02x:%02x:%02x:%02x:%02x",
        PROBE_VARIANT_STR, g_ids.uid_str, g_ids.hostname, g_ids.ip_str, g_ids.host_ip_str,
        g_ids.mac_host[0], g_ids.mac_host[1], g_ids.mac_host[2], g_ids.mac_host[3],
        g_ids.mac_host[4], g_ids.mac_host[5]);

    watchdog_enable(PROBE_WATCHDOG_MS, true);
    uint32_t t_prev = time_us_32(), loops = 0, t_sec = t_prev;
    for (;;) {
        uint32_t t0 = time_us_32();
#define PROF(i, call) do { call; uint32_t _t = time_us_32(); if (_t - t0 > g_stats.loop_part_max[i]) g_stats.loop_part_max[i] = _t - t0; t0 = _t; } while (0)
        PROF(0, tud_task());
        PROF(1, usbtrace_task());
        PROF(2, net_glue_poll());
        PROF(3, ncm_profile_task());
        PROF(4, sys_check_timeouts());
        PROF(5, net_services_task());
        PROF(6, led_task());
        PROF(7, blackbox_task());
        app_glue_task();                    /* the app's task(), net state, actions */
        watchdog_update();
        loops++;
        if (t0 - t_sec >= 1000000) { g_stats.loops_per_s = loops; loops = 0; t_sec = t0; }
        if (t0 - t_prev > g_stats.loop_max_us) g_stats.loop_max_us = t0 - t_prev;
        t_prev = t0;
        if (g_bootsel_at_ms &&
            (int32_t)(to_ms_since_boot(get_absolute_time()) - g_bootsel_at_ms) >= 0) {
            app_glue_shutdown();            /* pins and buses safe before the reboot */
            reset_usb_boot(0, 0);
        }
    }
}
