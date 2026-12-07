/* SPDX-License-Identifier: Apache-2.0 */
/* tapster: the touch-tip driver of the owner's tapster project as a usbnic
 * app (plan section 8, phase 2b). The device is composite: the network
 * function plus tapster's vendor HID interface (usage page 0xFF54, 64-byte
 * reports), so the tapster host tool keeps working. Protocol and behaviour
 * are those of tapster firmware 0.2.0: the portable core (tapster_core.c)
 * is the same code, here on usbnic/port.h instead of the original board
 * file. Step 2: HID only; the page shows the status, web actions follow.
 *
 * Safety (each an acceptance item):
 *  - early_init(): pulse and probe low, buttons released, before anything slow.
 *  - Button lines are open-drain: driven low or high-impedance, never high.
 *  - USB unmount/bus reset releases everything; suspend stops open-ended
 *    activity (endless trains, a held pulse line), as the original.
 *  - Before any reboot into the bootloader (HID command or POST /api/bootsel)
 *    armed tips are switched off first.
 *  - While the tip is driven, usbnic_set_busy(): no flash writes (interrupts
 *    off for 100-250 ms would lengthen a pulse).
 *  - While a HID client is talking (OUT report or tip activity in the last
 *    2 s, keep-alive set), usbnic_set_quiet_wanted(): recorder writes wait, at most 5 min,
 *    and then land only where tapster_core_quiet_break_ok() allows.
 */
#include <stdio.h>
#include <string.h>

#include "tusb.h"

#include "board.h"
#include "logring.h"                  /* LOG() */
#include "tapster_core.h"
#include "tapster_hal.h"
#include "usbnic/app.h"
#include "usbnic/http.h"
#include "usbnic/json.h"
#include "usbnic/port.h"
#include "usbnic/usb.h"

#ifndef USBNIC_TAPSTER_PULSE
#error "tapster: this board has no tapster pin map (board.h USBNIC_TAPSTER_*)"
#endif
#if PROBE_UART_LOG && (USBNIC_TAPSTER_PULSE <= 1 || USBNIC_TAPSTER_PROBE <= 1)
#error "tapster: the debug UART (GP0/GP1) would drive a tapster line"
#endif

/* GET_INFO page 2: the tapster core's version (behaviour = tapster 0.2.0);
 * build 1 marks the usbnic image. */
#define FW_MAJOR 0
#define FW_MINOR 2
#define FW_PATCH 0
#define FW_BUILD 1

#define REPORT_SIZE 64

static const tp_tip_cfg_t tip_cfg[] = {
    /* PULSE, ON, PLAY, MCU_PULSE, press ms, settle ms */
    {USBNIC_TAPSTER_PULSE, USBNIC_TAPSTER_ON, USBNIC_TAPSTER_PLAY, USBNIC_TAPSTER_READBACK, 300, 2000},
};

static const tp_board_t board = {
    .variant     = TP_VARIANT_RP2040_ZERO,
    .ntips       = sizeof(tip_cfg) / sizeof(tip_cfg[0]),
    .tips        = tip_cfg,
    .probe_pin   = USBNIC_TAPSTER_PROBE,
    .report_size = REPORT_SIZE,
    .features    = TP_FEAT_EDGE_TIMESTAMPS | TP_FEAT_TIME_SYNC | TP_FEAT_PROBE_OUT |
                   TP_FEAT_BOOTLOADER_CMD | TP_FEAT_TIP_READBACK | TP_FEAT_TIME_TX |
                   TP_FEAT_HOST_TIMEOUT,
    .fw_major    = FW_MAJOR,
    .fw_minor    = FW_MINOR,
    .fw_patch    = FW_PATCH,
    .fw_build    = FW_BUILD,
};

static struct {
    uint32_t hid_out, hid_in;
    bool alarm_ok, busy, in_shutdown;
    volatile bool reboot_ready;
} st;

/* ---- HAL on usbnic/port.h (the interrupt path is in RAM) ---- */

uint64_t TP_RAMFUNC(tapster_hal_now_us)(void) { return port_time_us64(); }
void TP_RAMFUNC(tapster_hal_pins_write)(uint32_t mask, uint32_t values) { port_pins_write(mask, values); }
void tapster_hal_pin_button(int pin, bool pressed) {
    if (pin >= 0) port_pin_open_drain((unsigned)pin, pressed);
}
bool tapster_hal_pin_read(int pin) { return pin >= 0 && port_pin_read((unsigned)pin); }
void TP_RAMFUNC(tapster_hal_timer_arm)(uint64_t at_us) { port_alarm_arm(at_us); }
void TP_RAMFUNC(tapster_hal_timer_cancel)(void) { port_alarm_cancel(); }
uint32_t TP_RAMFUNC(tapster_hal_irq_save)(void) { return port_irq_save(); }
void TP_RAMFUNC(tapster_hal_irq_restore)(uint32_t s) { port_irq_restore(s); }

/* The core calls this once the tips are off (and again on every poll after
 * that). usbnic reboots through its own path: shutdown(), then the reboot. */
void tapster_hal_reboot_bootloader(void) {
    tapster_hal_pins_write((1u << USBNIC_TAPSTER_PULSE) | (1u << USBNIC_TAPSTER_PROBE), 0);
    if (st.in_shutdown) st.reboot_ready = true;
    else usbnic_request_bootloader();
}

bool tapster_hal_bootloader_allowed(void) {
    const char *why = usbnic_bootloader_blocked();
    if (why) LOG("tapster: HID BOOTLOADER refused (busy): %s", why);
    return !why;
}

/* A spurious call (port.h) is harmless: the core re-reads the time and
 * switches only edges that are due. */
static void TP_RAMFUNC(alarm_fire)(void) { tapster_core_timer_fire(); }

/* ---- busy and quiet rules ----
 * Busy (absolute: no flash writes, no update start, no buy) while the tip is
 * driven, and for a second after any HID command: a clock sync is a burst of
 * TIME commands, and a flash write (interrupts off for tens of ms) in the
 * middle of it would spoil the samples.
 * Quiet wanted (soft, capped: recorder writes only) while a HID client is
 * talking more slowly: an OUT report in the last 2 s, the tip active in the
 * last 2 s (a client waiting for INIT_DONE or PULSE_DONE sends nothing, then
 * its next command), or the keep-alive set.
 * A capped write lands only in a 20 ms gap with the tip idle
 * (tapster_core_quiet_break_ok). */
#define HID_QUIET_MS 1000
static uint32_t last_hid_ms;
static bool hid_seen;                   /* a HID report has arrived (0 is not "just now") */

static void update_busy(void) {
    bool b = tapster_core_active() || (hid_seen && port_time_ms() - last_hid_ms < HID_QUIET_MS);
    if (b != st.busy) {
        st.busy = b;
        usbnic_set_busy(b);
    }
    usbnic_set_quiet_wanted(tapster_core_quiet_wanted());
}

/* ---- HID function (usbnic/usb.h) ---- */

static const uint8_t hid_report_desc[] = {
    HID_USAGE_PAGE_N(TP_USAGE_PAGE, 2),
    HID_USAGE(TP_USAGE),
    HID_COLLECTION(HID_COLLECTION_APPLICATION),
        HID_USAGE(0x02),
        HID_LOGICAL_MIN(0x00),
        HID_LOGICAL_MAX_N(0xFF, 2),
        HID_REPORT_SIZE(8),
        HID_REPORT_COUNT(REPORT_SIZE),
        HID_INPUT(HID_DATA | HID_VARIABLE | HID_ABSOLUTE),
        HID_USAGE(0x03),
        HID_LOGICAL_MIN(0x00),
        HID_LOGICAL_MAX_N(0xFF, 2),
        HID_REPORT_SIZE(8),
        HID_REPORT_COUNT(REPORT_SIZE),
        HID_OUTPUT(HID_DATA | HID_VARIABLE | HID_ABSOLUTE),
    HID_COLLECTION_END,
};

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance) {
    (void)instance;
    return hid_report_desc;
}

/* interrupt IN + OUT on one endpoint number, 64 bytes, 1 ms */
static uint8_t hid_ep;                 /* endpoint number, from the layout */

static uint16_t hid_desc(uint8_t *out, uint16_t max, const usbnic_usb_alloc_t *a) {
    hid_ep = a->ep[0];
    const uint8_t d[] = {TUD_HID_INOUT_DESCRIPTOR(a->first_itf, a->first_str, HID_ITF_PROTOCOL_NONE,
                                                  sizeof hid_report_desc, a->ep[0],
                                                  (uint8_t)(0x80 | a->ep[0]), CFG_TUD_HID_EP_BUFSIZE, 1)};
    if (max < sizeof d) return 0;
    memcpy(out, d, sizeof d);
    return (uint16_t)sizeof d;
}

static const char *const hid_strings[] = {"tapster control"};
static const usbnic_usb_function_t hid_function = {
    .name = "tapster-hid",
    .itf_count = 1,
    .ep_count = 1,
    .str_count = 1,
    .strings = hid_strings,
    .desc = hid_desc,
    .driver = NULL,                     /* TinyUSB's HID class (app_tusb_config.h) */
};
static const usbnic_usb_function_t *const usb_functions[] = {&hid_function, NULL};

/* Queued responses and events go out as soon as the IN endpoint is free:
 * from the main loop, right after a command and after each completed report. */
static void hid_send(void) {
    static uint8_t buf[REPORT_SIZE];
    if (!tud_hid_ready()) return;
    if (tapster_core_take_report(buf, sizeof buf) > 0 && tud_hid_report(0, buf, sizeof buf))
        st.hid_in++;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type,
                           uint8_t const *buf, uint16_t len) {
    (void)instance;
    (void)report_id;
    if (type != HID_REPORT_TYPE_OUTPUT && type != HID_REPORT_TYPE_INVALID) return;
    st.hid_out++;
    last_hid_ms = port_time_ms();
    hid_seen = true;
    tapster_core_handle_report(buf, len);
    update_busy();                      /* before the core's flash work in this loop pass */
    hid_send();
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type,
                               uint8_t *buf, uint16_t reqlen) {
    (void)instance;
    (void)report_id;
    (void)type;
    (void)buf;
    (void)reqlen;
    return 0;
}

/* TIME_TX: the time the USB interrupt reported the report delivered. The
 * original takes it here in the device task; next to lwIP that is up to
 * several ms late under network load, so the interrupt's time is used. */
void tud_hid_report_complete_cb(uint8_t instance, uint8_t const *report, uint16_t len) {
    (void)instance;
    (void)report;
    (void)len;
    uint64_t t = usbnic_usb_in_done_us((uint8_t)(0x80 | hid_ep));
    tapster_core_report_sent(t ? t : port_time_us64());
    hid_send();
}

/* ---- web actions (step 3) ----
 * tapster.tap (width_ms), tapster.repeat (width_ms, period_ms, count; 0 =
 * until cancelled), tapster.arm, tapster.disarm. They run on the core's
 * pulse scheduler. One owner at a time: while the HID side drives the tip a
 * start answers 409; while a web job runs, HID commands on the tip answer
 * TP_BUSY (tapster_core.h). A job ends by itself when its train or arm/disarm
 * sequence ends; cancel releases the tip at once; link down cancels it
 * (app.h link policy). */

static enum { WJ_NONE, WJ_PULSE, WJ_ARM, WJ_DISARM } wj;
static uint8_t wj_count;
static uint32_t wj_t0_ms, wj_max_ms;   /* endless web train: started, limit */

/* Endless (count=0) web trains stop by themselves after this long, so a
 * closed browser tab cannot leave the tip tapping; max_s sets it lower. */
#define ENDLESS_MAX_S 600u

/* Plain decimal digits, at most maxdigits of them (so no overflow, and a
 * value usbnic_job_param truncated to its buffer is refused, not misread);
 * *end is set after the last digit. */
static bool parse_digits(const char *s, int maxdigits, uint32_t *v, const char **end) {
    uint32_t x = 0;
    int n = 0;
    for (; *s >= '0' && *s <= '9'; s++) {
        if (++n > maxdigits) return false;
        x = x * 10 + (uint32_t)(*s - '0');
    }
    *v = x;
    *end = s;
    return n > 0;
}

static bool parse_uint(const char *s, int maxdigits, uint32_t lo, uint32_t hi, uint32_t *out) {
    const char *end;
    uint32_t v;
    if (!parse_digits(s, maxdigits, &v, &end) || *end || v < lo || v > hi) return false;
    *out = v;
    return true;
}

/* "50" or "50.5": ms in 0.1 ms steps (the core's pulse unit), into tenths.
 * Range-checked after scaling, which cannot wrap: at most 5 integer digits. */
static bool parse_tenths(const char *s, uint32_t lo, uint32_t hi, uint32_t *out) {
    const char *end;
    uint32_t v;
    if (!parse_digits(s, 5, &v, &end)) return false;
    v *= 10;
    if (*end == '.' && end[1] >= '0' && end[1] <= '9' && !end[2]) v += (uint32_t)(end[1] - '0');
    else if (*end) return false;
    if (v < lo || v > hi) return false;
    *out = v;
    return true;
}

static int status_http(uint8_t st) {
    return st == TP_OK ? 0 : st == TP_BUSY || st == TP_BAD_STATE ? 409 : 400;
}

#define MAX_TENTHS 65535u               /* 6553.5 ms: the protocol's 16-bit pulse fields */

static int pulse_start(const usbnic_job_t *job, bool repeat) {
    char v[16];
    uint32_t width = 500, period = 0, count = 1;     /* 50 ms */
    if (usbnic_job_param(job, "width_ms", v, sizeof v) && !parse_tenths(v, 1, MAX_TENTHS, &width)) return 400;
    if (repeat) {
        period = 2000;                               /* 200 ms */
        count = 10;
        if (usbnic_job_param(job, "period_ms", v, sizeof v) && !parse_tenths(v, 2, MAX_TENTHS, &period))
            return 400;
        if (usbnic_job_param(job, "count", v, sizeof v) && !parse_uint(v, 3, 0, 255, &count)) return 400;
        if (period <= width) return 400;
    }
    uint32_t max_s = ENDLESS_MAX_S;
    if (repeat && usbnic_job_param(job, "max_s", v, sizeof v) && !parse_uint(v, 3, 1, ENDLESS_MAX_S, &max_s))
        return 400;
    uint32_t unarmed = 0;
    if (usbnic_job_param(job, "unarmed", v, sizeof v) && !parse_uint(v, 1, 0, 1, &unarmed)) return 400;
    if (tapster_core_active()) {                     /* the HID side owns the tip */
        usbnic_action_why("busy: the HID host tool is driving the tip");
        return 409;
    }
    /* A pulse on a clicker that is not playing touches nothing: with a
     * readback line, refuse unless the tip is alive, or unarmed=1 asks for
     * the pulse anyway (scope, bench without a clicker). HID is unchanged. */
    if (tip_cfg[0].mcu_pulse != TP_NO_PIN && !(tapster_core_alive_mask() & 1) && !unarmed) {
        usbnic_action_why("tip not armed (readback idle): arm it, or unarmed=1");
        return 409;
    }
    int e = status_http(tapster_core_web_pulse(1, width * 100, period * 100, (uint8_t)count));
    if (e) return e;
    update_busy();      /* now: the core's flash work later in this pass must see it */
    wj = WJ_PULSE;
    wj_count = (uint8_t)count;
    wj_t0_ms = port_time_ms();
    wj_max_ms = max_s * 1000u;
    usbnic_action_progress(0, count == 0 ? "until cancelled" : "pulsing");
    return 0;
}

static int tap_start(const usbnic_job_t *job) { return pulse_start(job, false); }
static int repeat_start(const usbnic_job_t *job) { return pulse_start(job, true); }

static int arm_start(const usbnic_job_t *job) {
    (void)job;
    if (tapster_core_active()) {
        usbnic_action_why("busy: the tip is being driven");
        return 409;
    }
    int e = status_http(tapster_core_web_init(1));
    if (e) return e;
    update_busy();
    wj = WJ_ARM;
    usbnic_action_progress(0, "arming (up to ~10 s)");
    return 0;
}

static int disarm_start(const usbnic_job_t *job) {
    (void)job;
    if (tapster_core_active()) {
        usbnic_action_why("busy: the tip is being driven");
        return 409;
    }
    int e = status_http(tapster_core_web_disarm(1));
    if (e) return e;
    update_busy();
    wj = WJ_DISARM;
    usbnic_action_progress(0, "disarming");
    return 0;
}

static void web_cancel(void) {
    tapster_core_web_abort();           /* pins released before this returns */
    wj = WJ_NONE;
}

static void web_job_task(void) {
    if (wj == WJ_NONE) return;
    tapster_web_status_t ws;
    tapster_core_web_status(&ws);
    char msg[80];
    switch (wj) {
    case WJ_PULSE:
        if (ws.pulsing && wj_count == 0 && port_time_ms() - wj_t0_ms >= wj_max_ms) {
            tapster_core_web_abort();           /* the endless-train limit */
            snprintf(msg, sizeof msg, "stopped at the %lu s limit for endless trains",
                     (unsigned long)(wj_max_ms / 1000));
            usbnic_action_done(true, msg);
            break;
        }
        if (ws.pulsing) {
            snprintf(msg, sizeof msg, "%u pulses", ws.pulses);
            usbnic_action_progress(wj_count ? (uint8_t)(ws.pulses * 100u / wj_count) : 0, msg);
            return;
        }
        snprintf(msg, sizeof msg, "%u pulse%s, last width %lu.%03lu ms", ws.pulses, ws.pulses == 1 ? "" : "s",
                 (unsigned long)(ws.last_width_us / 1000), (unsigned long)(ws.last_width_us % 1000));
        usbnic_action_done(ws.pulses == wj_count, msg);
        break;
    case WJ_ARM:
        if (ws.init_running) return;
        usbnic_action_done(ws.init_ok & 1, !(ws.init_ok & 1) ? "arm failed: the tip did not start playing"
                                           : (ws.init_verified & 1) ? "armed (readback toggling)"
                                                                    : "armed (not verified: no readback)");
        break;
    case WJ_DISARM:
        if (ws.disarm_running) return;
        usbnic_action_done(!(ws.disarm_pressed & 1) || (ws.disarm_ok & 1),
                           !(ws.disarm_pressed & 1) ? "the tip was not playing: nothing pressed"
                           : (ws.disarm_ok & 1)     ? "disarmed (tip stopped)"
                                                    : "ON pressed, but the tip is still playing");
        break;
    default:
        break;
    }
    wj = WJ_NONE;
}

static const usbnic_action_t act_tap = {
    .id = "tapster.tap", .title = "Tap once (width_ms; unarmed=1 to pulse a tip that is not playing)", .start = tap_start, .cancel = web_cancel};
static const usbnic_action_t act_repeat = {
    .id = "tapster.repeat", .title = "Tap repeatedly (width_ms, period_ms, count; 0 = until stopped, at most max_s, default 600)",
    .start = repeat_start, .cancel = web_cancel};
static const usbnic_action_t act_arm = {
    .id = "tapster.arm", .title = "Arm the tip (switch the clicker on and playing)", .start = arm_start,
    .cancel = web_cancel};
static const usbnic_action_t act_disarm = {
    .id = "tapster.disarm", .title = "Disarm the tip (switch the clicker off)", .start = disarm_start,
    .cancel = web_cancel};

/* ---- app ---- */

static void tapster_early_init(void) {
    for (unsigned i = 0; i < board.ntips; i++) {
        port_pin_output((unsigned)tip_cfg[i].pulse, false);    /* no touch */
        port_pin_input((unsigned)tip_cfg[i].on);                /* released (converter pull-up) */
        port_pin_input((unsigned)tip_cfg[i].play);
        if (tip_cfg[i].mcu_pulse != TP_NO_PIN) port_pin_input((unsigned)tip_cfg[i].mcu_pulse);
    }
    port_pin_output(USBNIC_TAPSTER_PROBE, false);
    st.alarm_ok = port_alarm_init(alarm_fire);
    tapster_core_init(&board);
}

extern const usbnic_file_t tapster_files[];        /* www/, embedded (app.cmake) */
extern const unsigned tapster_files_count;

static void tapster_init(void) {
    usbnic_http_static(tapster_files, tapster_files_count);
    usbnic_action_register(&act_tap);
    usbnic_action_register(&act_repeat);
    usbnic_action_register(&act_arm);
    usbnic_action_register(&act_disarm);
    if (!st.alarm_ok) LOG("tapster: no hardware alarm free: pulses will not run");
    LOG("tapster: tip 0 pulse GP%d on GP%d play GP%d readback GP%d, probe GP%d", USBNIC_TAPSTER_PULSE,
        USBNIC_TAPSTER_ON, USBNIC_TAPSTER_PLAY, USBNIC_TAPSTER_READBACK, USBNIC_TAPSTER_PROBE);
}

static void tapster_task(void) {
    tapster_core_poll();
    web_job_task();
    hid_send();
    update_busy();
}

static void tapster_on_usb(usbnic_usb_event_t e) {
    if (e == USBNIC_USB_UNMOUNTED) tapster_core_usb_lost(true);
    else if (e == USBNIC_USB_SUSPENDED) tapster_core_usb_lost(false);
    update_busy();
}

/* Pin states read back from the hardware (port_pin_state): the safety
 * checks in hosttest and the page use these, not the core's idea of them. */
static void pin_push_pull(json_t *j, const char *name, unsigned pin) {
    port_pin_state_t p = port_pin_state(pin);
    json_obj(j, name);
    json_bool(j, "driven", p.driven);
    json_u32(j, "out", p.out);                  /* what the CPU drives */
    json_u32(j, "level", p.in);                 /* the pad: differs if loaded externally */
    json_obj_end(j);
}

/* open-drain button: "released" (high-impedance), "pressed" (driven low);
 * "DRIVEN-HIGH" must never appear */
static const char *button_state(unsigned pin) {
    port_pin_state_t p = port_pin_state(pin);
    return !p.driven ? "released" : p.out ? "DRIVEN-HIGH" : "pressed";
}

/* Before any reboot: the tips off first, as the BOOTLOADER command does
 * (ON pressed on armed tips for press_ms, released, 200 ms). Bounded, in
 * case press_ms was set long; the lines are released at the end anyway. */
static void tapster_shutdown(void) {
    /* feeds the watchdog itself: the disarm takes press_ms + 200 ms */
    st.in_shutdown = true;
    tapster_core_disarm_for_reboot();   /* no-op if the HID command started it */
    uint32_t t0 = port_time_ms();
    while (!st.reboot_ready && port_time_ms() - t0 < 3000) {
        tapster_core_poll();
        port_watchdog_feed();
    }
    port_pins_write((1u << USBNIC_TAPSTER_PULSE) | (1u << USBNIC_TAPSTER_PROBE), 0);
    for (unsigned i = 0; i < board.ntips; i++) {
        tapster_hal_pin_button(tip_cfg[i].on, false);
        tapster_hal_pin_button(tip_cfg[i].play, false);
    }
    port_pin_state_t pu = port_pin_state(USBNIC_TAPSTER_PULSE), pr = port_pin_state(USBNIC_TAPSTER_PROBE);
    LOG("tapster: before reboot (read back): pulse %s %u, on %s, play %s, probe %s %u%s",
        pu.driven ? "driven" : "not driven", pu.in, button_state(USBNIC_TAPSTER_ON),
        button_state(USBNIC_TAPSTER_PLAY), pr.driven ? "driven" : "not driven", pr.in,
        st.reboot_ready ? "" : " (disarm timed out)");
}

static void tapster_info(json_t *j) {
    json_u32(j, "tips", board.ntips);
    json_u32(j, "busy", tapster_core_busy_mask());
    json_u32(j, "armed", tapster_core_armed_mask());
    json_u32(j, "alive", tapster_core_alive_mask());
    json_bool(j, "active", tapster_core_active());
    json_bool(j, "quiet", tapster_core_quiet_wanted());  /* recorder held off (soft) */
    json_bool(j, "alarm_ok", st.alarm_ok);
    json_u32(j, "hid_out", st.hid_out);
    json_u32(j, "hid_in", st.hid_in);
    uint8_t web = tapster_core_web_mask();
    json_str(j, "owner", web ? "web" : tapster_core_active() ? "hid" : "none");
    tapster_web_status_t ws;
    tapster_core_web_status(&ws);
    json_u32(j, "pulses", ws.pulses);                   /* the current/last web train */
    json_u32(j, "last_width_us", ws.last_width_us);     /* measured, any job */
    json_u32(j, "host_timeout_ms", tapster_core_host_timeout_ms());   /* HID keep-alive, 0 = off */
    json_u32(j, "host_timeouts", tapster_core_host_timeouts());
    json_obj(j, "pins");                        /* tip 0 and the probe output */
    pin_push_pull(j, "pulse", USBNIC_TAPSTER_PULSE);
    json_str(j, "on", button_state(USBNIC_TAPSTER_ON));
    json_str(j, "play", button_state(USBNIC_TAPSTER_PLAY));
    json_u32(j, "readback", port_pin_state(USBNIC_TAPSTER_READBACK).in);
    pin_push_pull(j, "probe", USBNIC_TAPSTER_PROBE);
    json_obj_end(j);
}

const usbnic_app_t usbnic_app = {
    .name = "tapster",
    .early_init = tapster_early_init,
    .init = tapster_init,
    .task = tapster_task,
    .shutdown = tapster_shutdown,
    .info_json = tapster_info,
    .usb_functions = usb_functions,
    .on_usb = tapster_on_usb,
    .watchdog_ms = 500,                 /* as the original: a hung loop must not hold a touch */
    .quiet_break_ok = tapster_core_quiet_break_ok,
};
