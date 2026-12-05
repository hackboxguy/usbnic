/* SPDX-License-Identifier: Apache-2.0 */
/* usbnic core main loop: CDC-NCM USB network, DHCP, own-name DNS, mDNS,
 * HTTP (app), status LED, flight recorder, watchdog. */
#include "lwip/init.h"
#include "lwip/timeouts.h"
#include "tusb.h"
#include "usbnic/port.h"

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
#include "usbnic/app.h"

#define USBNIC_STR2(x) #x
#define USBNIC_STR(x) USBNIC_STR2(x)

extern uint8_t g_usb_config_index_last;
void usbnic_usb_init(void);

/* Identity of the image at a findable place: `strings <file.bin> | grep
 * usbnic-id:` works for every port and file format that is not compressed.
 * rp2 also has it as picotool binary info (ports/rp2/port.c). */
const char usbnic_id[] =
    "usbnic-id:app=" USBNIC_APP_NAME ";board=" USBNIC_BOARD_NAME ";chip=" USBNIC_CHIP_NAME
    ";version=" USBNIC_VERSION ";date=" USBNIC_SOURCE_DATE ";api=" USBNIC_STR(USBNIC_API_VERSION);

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
    port_init();
    logring_init();
    probe_ids_init();
    blackbox_init();
    LOG("boot: session %lu, reset reason %s, fw %s %s", (unsigned long)g_bb_session,
        g_ids.reset_reason, PROBE_VARIANT_STR, usbnic_id);   /* keeps usbnic_id in the image */
    led_init();                         /* 0.9 s R/G/B self-test */

    ncm_profile_init();
    usbnic_usb_init();                  /* configuration: network function + the app's */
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

    port_watchdog_start(PROBE_WATCHDOG_MS);
    uint32_t t_prev = port_time_us(), loops = 0, t_sec = t_prev;
    for (;;) {
        uint32_t t0 = port_time_us();
#define PROF(i, call) do { call; uint32_t _t = port_time_us(); if (_t - t0 > g_stats.loop_part_max[i]) g_stats.loop_part_max[i] = _t - t0; t0 = _t; } while (0)
        PROF(0, tud_task());
        PROF(1, usbtrace_task());
        PROF(2, net_glue_poll());
        PROF(3, ncm_profile_task());
        PROF(4, sys_check_timeouts());
        PROF(5, net_services_task());
        PROF(6, led_task());
        PROF(7, blackbox_task());
        app_glue_task();                    /* the app's task(), net state, actions */
        port_watchdog_feed();
        loops++;
        if (t0 - t_sec >= 1000000) { g_stats.loops_per_s = loops; loops = 0; t_sec = t0; }
        if (t0 - t_prev > g_stats.loop_max_us) g_stats.loop_max_us = t0 - t_prev;
        t_prev = t0;
        if (g_bootsel_at_ms &&
            (int32_t)(port_time_ms() - g_bootsel_at_ms) >= 0) {
            app_glue_shutdown();            /* pins and buses safe before the reboot */
            port_reboot_to_bootloader();
        }
    }
}
