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
#include "tcp_service.h"
#include "usbtrace.h"
#include "ws_server.h"
#include "usbnic_version.h"
#include "usbnic/app.h"

#define USBNIC_STR2(x) #x
#define USBNIC_STR(x) USBNIC_STR2(x)

extern uint8_t g_usb_config_index_last;
void usbnic_usb_init(void);
const char *usbnic_usb_layout(void);

/* Identity of the image at a findable place: `strings <file.bin> | grep
 * usbnic-id:` works for every port and file format that is not compressed.
 * rp2 also has it as picotool binary info (ports/rp2/port.c). */
const char usbnic_id[] =
    "usbnic-id:app=" USBNIC_APP_NAME ";board=" USBNIC_BOARD_NAME ";chip=" USBNIC_CHIP_NAME
    ";version=" USBNIC_VERSION ";date=" USBNIC_SOURCE_DATE ";api=" USBNIC_STR(USBNIC_API_VERSION);

/* USB event latency (stats.h): the interrupt time of the oldest event not
 * yet handled; tud_task() handles every queued event before it returns.
 * Every tud_task() call must be followed by usb_evt_latency(): the main
 * loop's part 0 and the NTB wait in linkoutput (net_glue.c). A tud_task()
 * without it would handle the event but leave its stamp, and the next
 * part 0 would count the event as waiting until then. */
static volatile uint32_t usb_evt_pending_since;   /* 0: none (time | 1) */

void USBNIC_RAMFUNC(tud_event_hook_cb)(uint8_t rhport, uint32_t eventid, bool in_isr) {
    (void)rhport;
    (void)eventid;
    if (in_isr && !usb_evt_pending_since) usb_evt_pending_since = port_time_us() | 1;
}

void usb_evt_latency(void) {
    uint32_t s = port_irq_save(), since = usb_evt_pending_since;
    usb_evt_pending_since = 0;
    port_irq_restore(s);
    if (!since) return;
    uint32_t lat = port_time_us() - (since & ~1u);   /* the stamp's |1 could make it 1 us late: -1 */
    if (lat > g_stats.usb_evt_lat_max_us) g_stats.usb_evt_lat_max_us = lat;
    g_stats.usb_evt_lat_hist[lat < 100 ? 0 : lat < 1000 ? 1 : lat < 10000 ? 2 : 3]++;
}

static void app_usb_event(usbnic_usb_event_t e) {
    if (usbnic_app.on_usb) usbnic_app.on_usb(e);
}

void tud_mount_cb(void) {
    g_stats.usb_mounts++;
    g_stats.usb_config = (uint8_t)(g_usb_config_index_last + 1);
    LOG("usb: mounted, config %u (%s)", g_stats.usb_config, usbnic_usb_layout());
    app_usb_event(USBNIC_USB_MOUNTED);
}

void tud_umount_cb(void) {
    LOG("usb: unmounted");
    g_stats.usb_config = 0;
    net_services_usb_reset();
    app_usb_event(USBNIC_USB_UNMOUNTED);
}

void tud_suspend_cb(bool remote_wakeup_en) {
    (void)remote_wakeup_en;
    LOG("usb: suspend");
    app_usb_event(USBNIC_USB_SUSPENDED);
}

void tud_resume_cb(void) {
    LOG("usb: resume");
    app_usb_event(USBNIC_USB_RESUMED);
}

int main(void) {
    port_power_init();                  /* before anything else: see boards/rp2350-can */
    if (usbnic_app.early_init) usbnic_app.early_init();   /* safe pin state first */
    port_watchdog_start(8000);          /* a hang during start-up resets (the update check: 4 s) */
    port_init();
    logring_init();
    probe_ids_init();
    blackbox_init();
    LOG("boot: session %lu, reset reason %s, fw %s %s", (unsigned long)g_bb_session,
        g_ids.reset_reason, PROBE_VARIANT_STR, usbnic_id);   /* keeps usbnic_id in the image */
    if (*port_reset_detail()) LOG("boot: %s", port_reset_detail());
    if (*port_power_detail()) LOG("boot: %s", port_power_detail());
    fwupd_boot();                       /* the last firmware update: finish or report it */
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

    port_watchdog_start(usbnic_app.watchdog_ms ? usbnic_app.watchdog_ms : PROBE_WATCHDOG_MS);
    uint32_t t_prev = port_time_us(), loops = 0, t_sec = t_prev;
    for (;;) {
        uint32_t t0 = port_time_us();
#define PROF(i, call) do { call; uint32_t _t = port_time_us(); if (_t - t0 > g_stats.loop_part_max[i]) g_stats.loop_part_max[i] = _t - t0; t0 = _t; } while (0)
        PROF(0, (tud_task(), usb_evt_latency()));
        PROF(1, usbtrace_task());
        PROF(2, net_glue_poll());
        PROF(3, ncm_profile_task());
        PROF(4, sys_check_timeouts());
        PROF(5, net_services_task());
        PROF(6, led_task());
        PROF(7, blackbox_task());
        PROF(8, app_glue_task());           /* the app's task(), net state, actions */
        PROF(9, tcp_services_flush());      /* raw TCP: this pass's sends as one segment */
        PROF(11, ws_task());                /* WebSocket: input, app callbacks, output (index 11
                                               at this position: indices 0-10 keep their meaning) */
#ifdef USBNIC_EXP_POWERLOG
        { void port_exp_task(void); port_exp_task(); }
#endif
        PROF(10, (fwupd_task(),             /* firmware update: trial window, reboots */
                  port_watchdog_feed()));
        loops++;
        if (t0 - t_sec >= 1000000) { g_stats.loops_per_s = loops; loops = 0; t_sec = t0; }
        if (t0 - t_prev > g_stats.loop_max_us) g_stats.loop_max_us = t0 - t_prev;
        t_prev = t0;
        if (g_bootsel_at_ms &&
            (int32_t)(port_time_ms() - g_bootsel_at_ms) >= 0) {
            app_glue_shutdown();            /* pins and buses safe before the reboot */
            LOG("boot: rebooting to the bootloader");
            blackbox_snapshot_now();        /* the last lines survive as /api/bb1.txt */
            port_reboot_to_bootloader();
        }
    }
}
