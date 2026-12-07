// SPDX-License-Identifier: Apache-2.0
// From the tapster project (firmware/common/test/test_core.c, the owner's own
// code), brought into usbnic under Apache-2.0 with the core (plan section 8).
// Tests apps/tapster/tapster_core.c, the same source file as the firmware.
//
// Host unit test for the portable core: fake HAL with simulated time, plus a
// model of the modified auto-clicker (the tapster project's docs/spec.md §3.0.1):
//   OFF --ON--> PAUSED --PLAY--> PLAYING, PLAY toggles PAUSED/PLAYING,
//   ON from PAUSED/PLAYING -> OFF; MCU_PULSE toggles (~363 ms) only when PLAYING.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quiet_gate.h"
#include "tapster_core.h"
#include "tapster_hal.h"

// ---- Fake HAL ----------------------------------------------------------------

#define PIN_PULSE 0
#define PIN_ON    5
#define PIN_PLAY  10
#define PIN_MCU   29
#define PIN_PROBE 15

static uint64_t now_us = 1000000;
static uint32_t out_pins;           // push-pull levels
static bool     pressed[32];        // button pins driven low
static bool     timer_armed;
static uint64_t timer_at;
static bool     in_irq;
static uint64_t irq_late_us;      // simulated interrupt latency (one-shot)

uint64_t tapster_hal_now_us(void) { return now_us; }
void tapster_hal_pins_write(uint32_t mask, uint32_t values) { out_pins = (out_pins & ~mask) | (values & mask); }
void tapster_hal_pin_button(int pin, bool p) { if (pin >= 0) pressed[pin] = p; }
void tapster_hal_timer_arm(uint64_t at) { timer_armed = true; timer_at = at; }
void tapster_hal_timer_cancel(void) { timer_armed = false; }
uint32_t tapster_hal_irq_save(void) { return 0; }
void tapster_hal_irq_restore(uint32_t s) { (void)s; }
static bool rebooted;
void tapster_hal_reboot_bootloader(void) { rebooted = true; }
static bool boot_allowed = true;
bool tapster_hal_bootloader_allowed(void) { return boot_allowed; }

// ---- Clicker model -----------------------------------------------------------

enum { C_OFF, C_PAUSED, C_PLAYING };
static int      clicker = C_OFF;
static bool     last_on, last_play;
static uint64_t play_since;
static int      presses_on, presses_play;

bool tapster_hal_pin_read(int pin)
{
    if (pin != PIN_MCU)
        return false;
    if (clicker != C_PLAYING)
        return false;
    uint64_t ph = (now_us - play_since) % 363000;
    return ph < 136000;
}

static void clicker_step(void)
{
    // Act on release (press -> release), like a real momentary button.
    if (last_on && !pressed[PIN_ON]) {
        presses_on++;
        clicker = (clicker == C_OFF) ? C_PAUSED : C_OFF;
    }
    if (last_play && !pressed[PIN_PLAY]) {
        presses_play++;
        if (clicker == C_PAUSED) { clicker = C_PLAYING; play_since = now_us; }
        else if (clicker == C_PLAYING) clicker = C_PAUSED;
    }
    last_on = pressed[PIN_ON];
    last_play = pressed[PIN_PLAY];
}

// ---- Board -------------------------------------------------------------------

static const tp_tip_cfg_t tip_cfg[] = { { PIN_PULSE, PIN_ON, PIN_PLAY, PIN_MCU, 300, 2000 } };
static const tp_board_t board = {
    .variant = TP_VARIANT_RP2040_ZERO, .ntips = 1, .tips = tip_cfg, .probe_pin = PIN_PROBE,
    .report_size = 64,
    .features = TP_FEAT_EDGE_TIMESTAMPS | TP_FEAT_TIME_SYNC | TP_FEAT_PROBE_OUT |
                TP_FEAT_BOOTLOADER_CMD | TP_FEAT_TIP_READBACK | TP_FEAT_HOST_TIMEOUT,
    .fw_major = 0, .fw_minor = 1,
};

// ---- Harness -----------------------------------------------------------------

#define MAXMSG 4096
static uint8_t msgs[MAXMSG][8];
static int     nmsgs;

static void collect(void)
{
    uint8_t buf[64];
    int n;
    while ((n = tapster_core_take_report(buf, sizeof(buf))) > 0) {
        for (int i = 0; i < n && nmsgs < MAXMSG; i++)
            memcpy(msgs[nmsgs++], &buf[i * 8], 8);
        tapster_core_report_sent(now_us + 300); // pretend the host polls 300 us later
    }
}

static void run_us(uint64_t dur)
{
    uint64_t end = now_us + dur;
    while (now_us < end) {
        now_us += 50;
        if (timer_armed && now_us >= timer_at + irq_late_us) {
            timer_armed = false;
            irq_late_us = 0;
            in_irq = true;
            tapster_core_timer_fire();
            in_irq = false;
        }
        clicker_step();
        tapster_core_poll();
        collect();
    }
}

static void send(uint8_t op, uint8_t seq, const uint8_t *args, int n)
{
    uint8_t m[8] = {op, seq};
    if (args)
        memcpy(&m[2], args, n);
    tapster_core_handle_report(m, 8);
    collect();
}

static int find(uint8_t op, uint8_t seq, int from)
{
    for (int i = from; i < nmsgs; i++)
        if (msgs[i][0] == op && msgs[i][1] == seq)
            return i;
    return -1;
}

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

static void reset(int clicker_state)
{
    tapster_core_usb_lost(true);
    nmsgs = 0;
    clicker = clicker_state;
    play_since = now_us;
    presses_on = presses_play = 0;
    memset(pressed, 0, sizeof(pressed));
    last_on = last_play = false;
    run_us(2000000); // let readback settle
    nmsgs = 0;
}

// ---- Tests -------------------------------------------------------------------

static void test_info(void)
{
    printf("test_info\n");
    uint8_t a[1] = {0};
    send(TP_CMD_GET_INFO, 1, a, 1);
    int r = find(TP_RESPONSE(TP_CMD_GET_INFO), 1, 0);
    CHECK(r >= 0, "no response");
    if (r >= 0) {
        CHECK(msgs[r][2] == TP_OK, "status %d", msgs[r][2]);
        CHECK(msgs[r][5] == TP_VARIANT_RP2040_ZERO && msgs[r][6] == 1 && msgs[r][7] == 64,
              "page0 %d %d %d", msgs[r][5], msgs[r][6], msgs[r][7]);
    }
    send(0x07, 2, NULL, 0); // unknown command
    r = find(TP_RESPONSE(0x07), 2, 0);
    CHECK(r >= 0 && msgs[r][2] == TP_UNSUPPORTED, "unknown op not UNSUPPORTED");
}

static void test_pulse_train(void)
{
    printf("test_pulse_train\n");
    reset(C_PLAYING);
    // 3 pulses, 25 ms wide, 100 ms period
    uint8_t a[6] = {0x01};
    a[1] = 250 & 0xff; a[2] = 250 >> 8; a[3] = 1000 & 0xff; a[4] = 1000 >> 8; a[5] = 3;
    uint64_t t0 = now_us;
    send(TP_CMD_PULSE, 7, a, 6);
    int r = find(TP_RESPONSE(TP_CMD_PULSE), 7, 0);
    CHECK(r >= 0 && msgs[r][2] == TP_OK, "PULSE not OK");

    send(TP_CMD_PULSE, 8, a, 6);
    r = find(TP_RESPONSE(TP_CMD_PULSE), 8, 0);
    CHECK(r >= 0 && msgs[r][2] == TP_BUSY, "second PULSE should be BUSY");

    run_us(400000);
    uint32_t t[8];
    int ne = 0;
    for (int i = 0; i < nmsgs; i++)
        if (msgs[i][0] == TP_EV_EDGE && msgs[i][1] == 7 && ne < 8) {
            CHECK(msgs[i][3] == (ne % 2 == 0), "edge %d level %d", ne, msgs[i][3]);
            t[ne++] = tp_get_u32(&msgs[i][4]);
        }
    CHECK(ne == 6, "edges %d (want 6)", ne);
    if (ne == 6) {
        long first = (long)(t[0] - (uint32_t)t0);
        CHECK(first >= 0 && first <= 150, "first edge after %ld us", first);
        for (int k = 0; k < 3; k++) {
            long w = (long)(t[2 * k + 1] - t[2 * k]);
            CHECK(w >= 24950 && w <= 25050, "width %ld us", w);
        }
        long p = (long)(t[4] - t[0]);
        CHECK(p >= 199950 && p <= 200050, "2 periods %ld us", p);
    }
    r = find(TP_EV_PULSE_DONE, 7, 0);
    CHECK(r >= 0 && tp_get_u16(&msgs[r][3]) == 3, "PULSE_DONE");
    CHECK((out_pins & 1) == 0, "PULSE left high");
}

static void test_late_first_edge(void)
{
    printf("test_late_first_edge\n");
    reset(C_PLAYING);
    irq_late_us = 300; // first edge fires 300 us late
    uint8_t a[6] = {0x01, 250, 0, 0, 0, 1}; // single 25 ms pulse
    send(TP_CMD_PULSE, 21, a, 6);
    run_us(50000);
    uint32_t t[2];
    int ne = 0;
    for (int i = 0; i < nmsgs && ne < 2; i++)
        if (msgs[i][0] == TP_EV_EDGE && msgs[i][1] == 21)
            t[ne++] = tp_get_u32(&msgs[i][4]);
    CHECK(ne == 2, "edges %d", ne);
    if (ne == 2) {
        long w = (long)(t[1] - t[0]);
        CHECK(w >= 24950 && w <= 25050, "late-start width %ld us (want 25000)", w);
    }
}

static void test_time_tx(void)
{
    printf("test_time_tx\n");
    reset(C_OFF);
    run_us(1000);
    uint64_t t_send = now_us;
    send(TP_CMD_TIME, 33, NULL, 0);
    run_us(1000);
    int resp = -1, tx = -1;
    for (int i = 0; i < nmsgs; i++) {
        if (msgs[i][0] == TP_RESPONSE(TP_CMD_TIME) && msgs[i][1] == 33)
            resp = i;
        if (msgs[i][0] == TP_EV_TIME_TX && msgs[i][1] == 33)
            tx = i;
    }
    CHECK(resp >= 0 && tx > resp, "TIME resp %d, TIME_TX %d", resp, tx);
    if (tx >= 0)
        CHECK(tp_get_u32(&msgs[tx][4]) == (uint32_t)(t_send + 300), "TIME_TX time %u",
              tp_get_u32(&msgs[tx][4]));
    int extra = 0;
    for (int i = 0; i < nmsgs; i++)
        extra += msgs[i][0] == TP_EV_TIME_TX;
    CHECK(extra == 1, "%d TIME_TX events", extra);
}

static void test_abort_and_limits(void)
{
    printf("test_abort_and_limits\n");
    reset(C_PLAYING);
    uint8_t a[6] = {0x01, 0x10, 0x00, 0x20, 0x00, 0}; // 1.6 ms / 3.2 ms, endless
    send(TP_CMD_PULSE, 1, a, 6);
    run_us(50000);
    uint8_t m[1] = {0};
    send(TP_CMD_ABORT, 2, m, 1);
    CHECK((out_pins & 1) == 0, "PULSE high after ABORT");
    CHECK(find(TP_EV_PULSE_DONE, 1, 0) >= 0, "no PULSE_DONE on abort");
    run_us(20000);
    CHECK(!timer_armed, "timer still armed");

    uint8_t big[6] = {0x01, 0x10, 0x27, 0, 0, 1}; // 1 s > max_press 0.5 s
    uint8_t lim[2] = {0xF4, 0x01};                // 500 ms
    send(TP_CMD_SET_LIMITS, 3, lim, 2);
    send(TP_CMD_PULSE, 4, big, 6);
    int r = find(TP_RESPONSE(TP_CMD_PULSE), 4, 0);
    CHECK(r >= 0 && msgs[r][2] == TP_LIMIT, "no LIMIT");

    uint8_t lv[3] = {0x01, TP_SIG_PULSE, 1};
    send(TP_CMD_SET_LEVEL, 5, lv, 3);
    CHECK((out_pins & 1) == 1, "manual PULSE not high");
    run_us(600000);
    CHECK((out_pins & 1) == 0, "max-press safety did not release");
    CHECK(find(TP_EV_SAFETY, 0, 0) >= 0, "no SAFETY event");
    uint8_t lim2[2] = {0x10, 0x27};
    send(TP_CMD_SET_LIMITS, 6, lim2, 2);
}

static void test_probe_mirror(void)
{
    printf("test_probe_mirror\n");
    reset(C_PLAYING);
    uint8_t p[2] = {TP_PROBE_MIRROR, 0};
    send(TP_CMD_SET_PROBE, 1, p, 2);
    uint8_t a[6] = {0x01, 100, 0, 0, 0, 1}; // 10 ms single
    send(TP_CMD_PULSE, 2, a, 6);
    run_us(5000);
    CHECK((out_pins & (1u << PIN_PROBE)) && (out_pins & 1), "probe not mirroring high");
    run_us(10000);
    CHECK(!(out_pins & (1u << PIN_PROBE)), "probe not mirroring low");
    uint8_t off[2] = {TP_PROBE_OFF, 0};
    send(TP_CMD_SET_PROBE, 3, off, 2);
}

static void init_case(const char *name, int start, int want_on, int want_play)
{
    printf("test_tip_init (%s)\n", name);
    reset(start);
    uint8_t a[1] = {0x01};
    send(TP_CMD_TIP_INIT, 9, a, 1);
    int r = find(TP_RESPONSE(TP_CMD_TIP_INIT), 9, 0);
    CHECK(r >= 0 && msgs[r][2] == TP_OK, "TIP_INIT not OK");
    uint8_t pa[6] = {0x01, 10, 0, 0, 0, 1};
    send(TP_CMD_PULSE, 10, pa, 6);
    r = find(TP_RESPONSE(TP_CMD_PULSE), 10, 0);
    CHECK(r >= 0 && msgs[r][2] == TP_BUSY, "PULSE during init not BUSY");

    run_us(15000000);
    r = find(TP_EV_INIT_DONE, 9, 0);
    CHECK(r >= 0, "no INIT_DONE");
    if (r >= 0)
        CHECK(msgs[r][3] == 1 && msgs[r][4] == 1, "ok=%d verified=%d", msgs[r][3], msgs[r][4]);
    CHECK(clicker == C_PLAYING, "clicker not PLAYING (state %d)", clicker);
    CHECK(presses_on == want_on && presses_play == want_play, "presses ON %d PLAY %d (want %d %d)",
          presses_on, presses_play, want_on, want_play);
    CHECK(!pressed[PIN_ON] && !pressed[PIN_PLAY], "button left pressed");

    uint8_t s[1] = {0};
    send(TP_CMD_GET_STATUS, 11, s, 0);
    r = find(TP_RESPONSE(TP_CMD_GET_STATUS), 11, 0);
    CHECK(r >= 0 && msgs[r][4] == 1 && msgs[r][5] == 1, "status armed=%d alive=%d",
          r >= 0 ? msgs[r][4] : -1, r >= 0 ? msgs[r][5] : -1);
}

static void test_tip_init_failure(void)
{
    printf("test_tip_init (dead tip)\n");
    reset(C_OFF);
    // Disconnect the model: buttons have no effect.
    uint8_t a[1] = {0x01};
    send(TP_CMD_TIP_INIT, 12, a, 1);
    for (int k = 0; k < 15000000 / 50; k++) { // like run_us but without clicker_step
        now_us += 50;
        tapster_core_poll();
        collect();
    }
    int r = find(TP_EV_INIT_DONE, 12, 0);
    CHECK(r >= 0 && msgs[r][3] == 0 && msgs[r][4] == 1, "dead tip should report ok=0 verified=1");
}

static void test_bootloader(void)
{
    printf("test_bootloader\n");
    reset(C_PLAYING);
    // mark armed through a quick init (already playing -> no presses)
    uint8_t a[1] = {0x01};
    send(TP_CMD_TIP_INIT, 1, a, 1);
    run_us(2000000);
    uint8_t bad[4] = {1, 2, 3, 4};
    send(TP_CMD_BOOTLOADER, 2, bad, 4);
    int r = find(TP_RESPONSE(TP_CMD_BOOTLOADER), 2, 0);
    CHECK(r >= 0 && msgs[r][2] == TP_BAD_ARG, "bad magic accepted");
    uint8_t good[4];
    tp_put_u32(good, TP_BOOTLOADER_MAGIC);
    // USBNIC: not allowed now (usbnic: an update or a trial): BUSY, nothing started
    boot_allowed = false;
    send(TP_CMD_BOOTLOADER, 4, good, 4);
    r = find(TP_RESPONSE(TP_CMD_BOOTLOADER), 4, 0);
    CHECK(r >= 0 && msgs[r][2] == TP_BUSY, "not answered BUSY while not allowed");
    CHECK(!tapster_core_reboot_pending() && !tapster_core_active(), "reboot started while not allowed");
    run_us(1000000);
    CHECK(!rebooted, "rebooted while not allowed");
    CHECK(clicker == C_PLAYING, "tip touched while not allowed (state %d)", clicker);
    boot_allowed = true;
    send(TP_CMD_BOOTLOADER, 3, good, 4);
    run_us(1000000);
    CHECK(rebooted, "did not reboot");
    CHECK(clicker == C_OFF, "tip not left OFF before reboot (state %d)", clicker);
}

// USBNIC: the busy rule (tapster_core_active) and the disarm before a reboot
// the core did not start (POST /api/bootsel).
static void test_usbnic_active(void)
{
    printf("test_usbnic_active\n");
    reset(C_PLAYING);
    CHECK(!tapster_core_active(), "active while idle");
    uint8_t a[6] = {0x01, 100, 0, 0, 0, 1}; // one 10 ms pulse
    send(TP_CMD_PULSE, 1, a, 6);
    CHECK(tapster_core_active(), "not active right after PULSE");
    run_us(20000);
    CHECK(!tapster_core_active(), "still active after the pulse");

    uint8_t lv[3] = {0x01, TP_SIG_PULSE, 1};
    send(TP_CMD_SET_LEVEL, 2, lv, 3);
    CHECK(tapster_core_active(), "held PULSE line not active");
    lv[2] = 0;
    send(TP_CMD_SET_LEVEL, 3, lv, 3);
    CHECK(!tapster_core_active(), "active after release");

    uint8_t t[1] = {0x01};
    send(TP_CMD_TIP_INIT, 4, t, 1);
    CHECK(tapster_core_active(), "TIP_INIT not active");
    run_us(3000000);
    CHECK(!tapster_core_active(), "active after TIP_INIT");
    CHECK(tapster_core_armed_mask() == 1, "armed mask %d", tapster_core_armed_mask());

    uint8_t e[6] = {0x01, 10, 0, 20, 0, 0}; // endless train
    send(TP_CMD_PULSE, 5, e, 6);
    tapster_core_usb_lost(false);           // suspend stops it
    CHECK(!tapster_core_active() && (out_pins & 1) == 0, "suspend left the train running");
}

static void test_usbnic_disarm(void)
{
    printf("test_usbnic_disarm\n");
    reset(C_PLAYING);
    uint8_t t[1] = {0x01};
    send(TP_CMD_TIP_INIT, 1, t, 1);
    run_us(2000000);
    uint8_t e[6] = {0x01, 10, 0, 20, 0, 0}; // endless train running
    send(TP_CMD_PULSE, 2, e, 6);
    run_us(10000);
    rebooted = false;
    tapster_core_disarm_for_reboot();
    CHECK(tapster_core_reboot_pending() && tapster_core_active(), "disarm not under way");
    CHECK((out_pins & 1) == 0, "PULSE high after disarm");
    tapster_core_disarm_for_reboot();       // a second call changes nothing
    run_us(1000000);
    CHECK(rebooted, "no reboot after the disarm");
    CHECK(clicker == C_OFF, "tip not OFF (state %d)", clicker);
    CHECK(presses_on == 1, "ON pressed %d times", presses_on);
}

// USBNIC: web actions: same scheduler, no HID events, one owner at a time.
static void test_usbnic_web(void)
{
    printf("test_usbnic_web\n");
    reset(C_PLAYING);
    tapster_web_status_t ws;
    // repeat 5 x 20 ms every 100 ms: ends on its own, measured width, no HID events
    CHECK(tapster_core_web_pulse(1, 20000, 100000, 5) == TP_OK, "web pulse refused");
    CHECK(tapster_core_web_mask() == 1 && tapster_core_active(), "web job not owning tip 0");
    uint8_t a[6] = {0x01, 10, 0, 0, 0, 1};
    send(TP_CMD_PULSE, 1, a, 6);                    // HID while the web owns the tip
    int r = find(TP_RESPONSE(TP_CMD_PULSE), 1, 0);
    CHECK(r >= 0 && msgs[r][2] == TP_BUSY, "HID PULSE during a web job not BUSY");
    uint8_t ab[1] = {0};
    send(TP_CMD_ABORT, 2, ab, 1);
    r = find(TP_RESPONSE(TP_CMD_ABORT), 2, 0);
    CHECK(r >= 0 && msgs[r][2] == TP_BUSY, "HID ABORT of a web job not BUSY");
    uint8_t s0[1] = {0};
    send(TP_CMD_GET_STATUS, 3, s0, 0);
    r = find(TP_RESPONSE(TP_CMD_GET_STATUS), 3, 0);
    CHECK(r >= 0 && msgs[r][3] == 1, "GET_STATUS does not show the web job as busy");
    run_us(600000);
    tapster_core_web_status(&ws);
    CHECK(!ws.pulsing && ws.pulses == 5, "web train: pulsing %d pulses %d", ws.pulsing, ws.pulses);
    CHECK(ws.last_width_us >= 19950 && ws.last_width_us <= 20100, "measured width %u", ws.last_width_us);
    int ev = 0;
    for (int i = 0; i < nmsgs; i++)
        ev += msgs[i][0] == TP_EV_EDGE || msgs[i][0] == TP_EV_PULSE_DONE;
    CHECK(ev == 0, "%d HID events from a web job", ev);
    CHECK(!tapster_core_active() && tapster_core_web_mask() == 0, "still owned after the train");

    // endless, cancelled: released at once
    CHECK(tapster_core_web_pulse(1, 20000, 40000, 0) == TP_OK, "endless refused");
    run_us(30000);
    tapster_core_web_abort();
    CHECK((out_pins & 1) == 0 && !tapster_core_active(), "web abort did not release");
    tapster_core_web_status(&ws);
    CHECK(!ws.pulsing, "still pulsing after abort");

    // limits and arguments
    CHECK(tapster_core_web_pulse(1, 0, 0, 1) == TP_BAD_ARG, "zero width accepted");
    CHECK(tapster_core_web_pulse(1, 20000, 20000, 2) == TP_BAD_ARG, "period == width accepted");
    CHECK(tapster_core_web_pulse(1, 20050, 0, 1) == TP_BAD_ARG, "width not in 100 us steps accepted");
    uint8_t lim[2] = {0xF4, 0x01};                  // max press 500 ms
    send(TP_CMD_SET_LIMITS, 9, lim, 2);
    CHECK(tapster_core_web_pulse(1, 600000, 0, 1) == TP_LIMIT, "600 ms over a 500 ms max press not LIMIT");
    uint8_t lim2[2] = {0x10, 0x27};                 // back to 10 s
    send(TP_CMD_SET_LIMITS, 10, lim2, 2);
    CHECK(!tapster_core_active(), "a refused web pulse left something running");

    // HID owns the tip: the web side sees it busy
    uint8_t e[6] = {0x01, 10, 0, 20, 0, 0};
    send(TP_CMD_PULSE, 4, e, 6);
    CHECK(tapster_core_active() && tapster_core_web_mask() == 0, "HID job not seen");
    CHECK(tapster_core_web_pulse(1, 20000, 0, 1) == TP_BUSY, "web pulse during a HID job not BUSY");
    send(TP_CMD_ABORT, 5, ab, 1);
    CHECK(!tapster_core_active(), "HID abort");

    // disarm: presses ON only on a playing tip, then checks it stopped
    presses_on = 0;
    CHECK(tapster_core_web_disarm(1) == TP_OK, "disarm refused");
    run_us(3000000);
    tapster_core_web_status(&ws);
    CHECK(ws.disarm_pressed == 1 && ws.disarm_ok == 1 && clicker == C_OFF && presses_on == 1,
          "disarm of a playing tip: pressed %d ok %d state %d presses %d", ws.disarm_pressed,
          ws.disarm_ok, clicker, presses_on);
    CHECK(tapster_core_web_disarm(1) == TP_OK, "second disarm refused");
    run_us(3000000);
    tapster_core_web_status(&ws);
    CHECK(ws.disarm_pressed == 0 && presses_on == 1 && clicker == C_OFF,
          "disarm of an OFF tip pressed ON (blind): presses %d state %d", presses_on, clicker);

    // web arm from OFF: no INIT_DONE over HID, result in the status
    nmsgs = 0;
    CHECK(tapster_core_web_init(1) == TP_OK, "web init refused");
    run_us(15000000);
    tapster_core_web_status(&ws);
    CHECK(!ws.init_running && ws.init_ok == 1 && ws.init_verified == 1 && clicker == C_PLAYING,
          "web arm: ok %d verified %d state %d", ws.init_ok, ws.init_verified, clicker);
    CHECK(find(TP_EV_INIT_DONE, 0, 0) < 0, "INIT_DONE sent over HID for a web arm");
}

// USBNIC: host keep-alive (SET_HOST_TIMEOUT) and max press on held buttons.
static uint8_t seqn = 0x60;

static int host_timeout(uint16_t v, uint16_t *now_in_force)
{
    uint8_t a[2];
    tp_put_u16(a, v);
    uint8_t q = ++seqn;
    send(TP_CMD_SET_HOST_TIMEOUT, q, a, 2);
    int r = find(TP_RESPONSE(TP_CMD_SET_HOST_TIMEOUT), q, 0);
    if (r < 0)
        return -1;
    *now_in_force = tp_get_u16(&msgs[r][3]);
    return msgs[r][2];
}

static int safety_events(uint8_t reason)
{
    int n = 0;
    for (int i = 0; i < nmsgs; i++)
        n += msgs[i][0] == TP_EV_SAFETY && msgs[i][3] == reason;
    return n;
}

static void endless(uint8_t seq)
{
    uint8_t a[6] = {0x01, 200, 0, 0xE8, 0x03, 0};   // 20 ms every 100 ms, endless
    send(TP_CMD_PULSE, seq, a, 6);
}

static void level(uint8_t sig, uint8_t lv)
{
    uint8_t a[3] = {0x01, sig, lv};
    send(TP_CMD_SET_LEVEL, ++seqn, a, 3);
}

static void test_usbnic_host_timeout(void)
{
    printf("test_usbnic_host_timeout\n");
    reset(C_OFF);
    uint8_t all[2] = {0xFF, 0xFF};
    send(TP_CMD_SET_EVENTS, 1, all, 2);
    uint16_t v = 1;
    CHECK(host_timeout(0xFFFF, &v) == TP_BAD_ARG && v == 0, "not off by default (or 0xFFFF not BAD_ARG): %u", v);
    uint16_t bad[] = {1, 199, 60001, 0xFFFE, 0xFFFF};
    for (unsigned k = 0; k < sizeof bad / sizeof bad[0]; k++)
        CHECK(host_timeout(bad[k], &v) == TP_BAD_ARG && v == 0, "%u accepted (now %u)", bad[k], v);
    CHECK(host_timeout(300, &v) == TP_OK && v == 300, "300 refused");
    CHECK(host_timeout(99, &v) == TP_BAD_ARG && v == 300, "bad value changed the state");
    uint32_t n0 = tapster_core_host_timeouts();

    // endless HID train, then silence: released after 300 ms, SAFETY HOST_TIMEOUT
    nmsgs = 0;
    endless(2);
    run_us(250000);
    CHECK(tapster_core_active(), "train stopped before the timeout");
    run_us(150000);
    CHECK(!tapster_core_active() && (out_pins & 1) == 0, "train still running after 400 ms of silence");
    CHECK(safety_events(TP_SAFETY_HOST_TIMEOUT) == 1 && tapster_core_host_timeouts() == n0 + 1,
          "events %d, count %u", safety_events(TP_SAFETY_HOST_TIMEOUT), tapster_core_host_timeouts() - n0);
    CHECK(host_timeout(0xFFFF, &v) == TP_BAD_ARG && v == 300, "timeout not kept after expiry");

    // keep-alives every 100 ms for 1.5 s: keeps running; then ABORT
    nmsgs = 0;
    endless(3);
    for (int k = 0; k < 15; k++) {
        run_us(100000);
        send(TP_CMD_GET_STATUS, ++seqn, NULL, 0);
    }
    CHECK(tapster_core_active() && safety_events(TP_SAFETY_HOST_TIMEOUT) == 0, "stopped despite keep-alives");
    uint8_t ab[1] = {0};
    send(TP_CMD_ABORT, 4, ab, 1);
    CHECK(!tapster_core_active(), "ABORT");

    // held lines: PULSE, ON, PLAY, each released by the timeout
    uint8_t sigs[3] = {TP_SIG_PULSE, TP_SIG_ON, TP_SIG_PLAY};
    for (int k = 0; k < 3; k++) {
        nmsgs = 0;
        level(sigs[k], 1);
        CHECK(tapster_core_active(), "held signal %d not active (busy rule, web 409)", sigs[k]);
        run_us(400000);
        bool held = sigs[k] == TP_SIG_PULSE ? (out_pins & 1) : sigs[k] == TP_SIG_ON ? pressed[PIN_ON] : pressed[PIN_PLAY];
        CHECK(!held && !tapster_core_active() && safety_events(TP_SAFETY_HOST_TIMEOUT) == 1,
              "held signal %d not released by the host timeout", sigs[k]);
    }
    reset(C_OFF);                                    // the button presses toggled the model
    CHECK(host_timeout(300, &v) == TP_OK, "set again");

    // bounded train: not affected (5 x 20 ms every 200 ms = ~1 s, no reports)
    nmsgs = 0;
    uint8_t b5[6] = {0x01, 200, 0, 0xD0, 0x07, 5};
    send(TP_CMD_PULSE, 5, b5, 6);
    run_us(1500000);
    int done = find(TP_EV_PULSE_DONE, 5, 0);
    CHECK(done >= 0 && tp_get_u16(&msgs[done][3]) == 5 && safety_events(TP_SAFETY_HOST_TIMEOUT) == 0,
          "bounded train cut by the host timeout");

    // web job: not affected
    CHECK(tapster_core_web_pulse(1, 20000, 100000, 0) == TP_OK, "web endless");
    run_us(1000000);
    tapster_web_status_t ws;
    tapster_core_web_status(&ws);
    CHECK(ws.pulsing && safety_events(TP_SAFETY_HOST_TIMEOUT) == 0, "web job cut by the host timeout");
    tapster_core_web_abort();

    // USB reset / unmount: off again; then the old-tool behaviour: endless runs on
    tapster_core_usb_lost(true);
    CHECK(host_timeout(0xFFFF, &v) == TP_BAD_ARG && v == 0, "not reset by usb_lost(true): %u", v);
    nmsgs = 0;
    endless(6);
    run_us(3000000);
    CHECK(tapster_core_active() && safety_events(TP_SAFETY_HOST_TIMEOUT) == 0, "old-tool endless train stopped");
    send(TP_CMD_ABORT, 7, ab, 1);
}

static void test_usbnic_button_max_press(void)
{
    printf("test_usbnic_button_max_press\n");
    reset(C_OFF);
    uint8_t all[2] = {0xFF, 0xFF};
    send(TP_CMD_SET_EVENTS, 1, all, 2);
    uint8_t lim[2] = {0xF4, 0x01};                  // 500 ms
    send(TP_CMD_SET_LIMITS, 2, lim, 2);
    uint8_t sigs[2] = {TP_SIG_ON, TP_SIG_PLAY};
    int pins[2] = {PIN_ON, PIN_PLAY};
    for (int k = 0; k < 2; k++) {
        nmsgs = 0;
        level(sigs[k], 1);
        run_us(450000);
        CHECK(pressed[pins[k]] && tapster_core_active(), "button %d released early", sigs[k]);
        run_us(150000);
        CHECK(!pressed[pins[k]] && !tapster_core_active() && safety_events(TP_SAFETY_MAX_PRESS) == 1,
              "button %d not released at max press (events %d)", sigs[k], safety_events(TP_SAFETY_MAX_PRESS));
    }
    // one timer per tip (as tapster 0.3.0): PLAY added 300 ms after ON goes
    // with ON at ON's limit; a second "ON 1" does not restart it
    nmsgs = 0;
    level(TP_SIG_ON, 1);
    run_us(300000);
    level(TP_SIG_PLAY, 1);
    level(TP_SIG_ON, 1);
    run_us(250000);
    CHECK(!pressed[PIN_ON] && !pressed[PIN_PLAY] && safety_events(TP_SAFETY_MAX_PRESS) == 1,
          "held buttons not released together at the first one's limit");
    reset(C_OFF);
    send(TP_CMD_SET_LIMITS, 5, lim, 2);
    // released by hand before the limit: no event; ABORT releases a held button
    nmsgs = 0;
    level(TP_SIG_ON, 1);
    run_us(100000);
    level(TP_SIG_ON, 0);
    run_us(600000);
    CHECK(safety_events(TP_SAFETY_MAX_PRESS) == 0, "event after a release by hand");
    level(TP_SIG_PLAY, 1);
    uint8_t ab[1] = {0};
    send(TP_CMD_ABORT, 3, ab, 1);
    CHECK(!pressed[PIN_PLAY] && !tapster_core_active(), "ABORT left PLAY held");
    // TIP_INIT takes held buttons over: no stray max-press event later
    nmsgs = 0;
    level(TP_SIG_PLAY, 1);
    uint8_t im[1] = {0x01};
    send(TP_CMD_TIP_INIT, 6, im, 1);
    run_us(15000000);
    CHECK(safety_events(TP_SAFETY_MAX_PRESS) == 0, "max-press event after TIP_INIT took the buttons over");
    uint8_t lim2[2] = {0x10, 0x27};                 // back to 10 s
    send(TP_CMD_SET_LIMITS, 4, lim2, 2);
    reset(C_OFF);
}

// USBNIC: the recorder's soft hold-off. quiet_wanted while a client talks
// (OUT in the last 2 s, keep-alive set); a write forced by the cap
// (core/diag/quiet_gate.c, ok_now = tapster_core_quiet_break_ok) never lands
// while a pulse is accepted or running, a line is held, a train runs or
// TIP_INIT runs, nor within 20 ms of an OUT report.
static void test_usbnic_quiet(void)
{
    printf("test_usbnic_quiet\n");
    reset(C_PLAYING);
    run_us(2100000);
    CHECK(!tapster_core_quiet_wanted(), "quiet wanted with no client");
    CHECK(tapster_core_quiet_break_ok(), "break refused while idle");

    uint8_t a0[1] = {0};
    send(TP_CMD_GET_STATUS, 1, a0, 1);
    CHECK(tapster_core_quiet_wanted(), "no quiet after an OUT report");
    CHECK(!tapster_core_quiet_break_ok(), "break allowed right after an OUT report");
    run_us(25000);
    CHECK(tapster_core_quiet_break_ok(), "break refused 25 ms after an OUT report");
    run_us(1900000);
    CHECK(tapster_core_quiet_wanted(), "quiet over before 2 s");
    run_us(100000);
    CHECK(!tapster_core_quiet_wanted(), "quiet still wanted after 2 s");

    uint16_t inforce = 0;
    CHECK(host_timeout(500, &inforce) == TP_OK && inforce == 500, "SET_HOST_TIMEOUT");
    run_us(5000000);                        // the client has gone quiet: no train to stop
    CHECK(tapster_core_quiet_wanted(), "keep-alive set but no quiet");
    CHECK(tapster_core_quiet_break_ok(), "break refused while idle with keep-alive");
    CHECK(host_timeout(0, &inforce) == TP_OK && inforce == 0, "keep-alive off");
    run_us(2100000);
    CHECK(!tapster_core_quiet_wanted(), "quiet after keep-alive off");

    // a held recorder write at its cap: the gate asks the core for the moment
    quiet_gate_t g = {0};
    uint32_t t = 1000;
    CHECK(!quiet_gate_step(&g, true, true, false, tapster_core_quiet_break_ok, t), "not held");
    t += QUIET_CAP_MS;
#define GATE() quiet_gate_step(&g, true, true, false, tapster_core_quiet_break_ok, t)

    uint8_t p[6] = {0x01, 0xF4, 0x01, 0, 0, 1};    // one 50 ms pulse
    send(TP_CMD_PULSE, 2, p, 6);                   // accepted, first edge not yet
    CHECK(!tapster_core_quiet_break_ok() && !GATE(), "released before the first edge");
    run_us(30000);                                 // 30 ms into the pulse: gap ok, pulse high
    CHECK((out_pins & 1) == 1, "pulse not high");
    CHECK(!tapster_core_quiet_break_ok() && !GATE(), "released during a pulse");
    run_us(30000);                                 // the pulse is over
    CHECK((out_pins & 1) == 0, "pulse still high");
    CHECK(GATE(), "not released after the pulse");
    CHECK(g.forced_n == 1, "forced %u", (unsigned)g.forced_n);

    // later steps of the same forced write: vetoed by a held level
    level(TP_SIG_PULSE, 1);
    run_us(30000);
    CHECK(!GATE(), "step during a held PULSE line");
    level(TP_SIG_PULSE, 0);
    run_us(30000);
    CHECK(GATE(), "step refused after the release");
    level(TP_SIG_ON, 1);
    run_us(30000);
    CHECK(!GATE(), "step during a held ON button");
    level(TP_SIG_ON, 0);
    run_us(30000);
    CHECK(GATE(), "step refused after the ON release");

    endless(++seqn);
    run_us(500000);
    CHECK(!GATE(), "step during an endless train");
    uint8_t ab[1] = {0x01};
    send(TP_CMD_ABORT, ++seqn, ab, 1);
    run_us(30000);
    CHECK(GATE(), "step refused after ABORT");

    clicker = C_OFF;                               // not alive: TIP_INIT presses buttons
    run_us(1500000);
    uint8_t ti[1] = {0x01};
    send(TP_CMD_TIP_INIT, ++seqn, ti, 1);
    run_us(30000);
    CHECK(tapster_core_active(), "TIP_INIT not running");
    CHECK(!GATE(), "step during TIP_INIT");
    run_us(15000000);                              // PLAY, ON, PLAY with settles and checks
    CHECK(!tapster_core_active(), "TIP_INIT still running");
    CHECK(GATE(), "step refused after TIP_INIT");
    CHECK(g.forced_n == 1, "forced %u", (unsigned)g.forced_n);
#undef GATE
}

// USBNIC: TIP_INIT is busy (tapster_core_active, and a capped recorder write
// is vetoed) at every 50 us step from the command until INIT_DONE is queued,
// through every press, settle and check, with no client report after the
// command; and not after. Each start state of the clicker.
static void init_busy_case(const char *name, int start, uint64_t min_us)
{
    printf("test_usbnic_init_busy (%s)\n", name);
    reset(start);
    uint8_t a[1] = {0x01};
    send(TP_CMD_TIP_INIT, ++seqn, a, 1);
    uint8_t q = seqn;
    uint64_t t0 = now_us;
    int gaps = 0, pressed_idle = 0;
    while (find(TP_EV_INIT_DONE, q, 0) < 0 && now_us - t0 < 20000000) {
        if (!tapster_core_active() || tapster_core_quiet_break_ok())
            gaps++;
        run_us(50);
        if ((pressed[PIN_ON] || pressed[PIN_PLAY]) && !tapster_core_active())
            pressed_idle++;
    }
    uint64_t took = now_us - t0;
    CHECK(find(TP_EV_INIT_DONE, q, 0) >= 0, "no INIT_DONE within 20 s");
    CHECK(gaps == 0, "%d steps not busy before INIT_DONE", gaps);
    CHECK(pressed_idle == 0, "%d steps with a button pressed and not busy", pressed_idle);
    CHECK(took >= min_us, "INIT_DONE after %llu us, expected the full sequence", (unsigned long long)took);
    CHECK(!tapster_core_active(), "still busy after INIT_DONE");
    printf("  INIT_DONE after %.3f s\n", took / 1e6);
}

// USBNIC: the rig's case. A HID client starts something long (TIP_INIT, a
// slow train) and then sends nothing until the done event. The 2 s quiet
// window after its last report runs out while the tip is busy; when the
// activity ends the client is still there (it is reading the event and about
// to send its next command). A recorder write due all along must not land
// right then: quiet stays wanted for 2 s after the activity ends. Simulated
// as the main loop does it: blackbox (gate, blocked = busy) sees the busy
// state of the previous pass, then the app's task polls the core.
static void quiet_after_case(const char *name, uint8_t op, const uint8_t *args, int n, uint8_t done_ev)
{
    printf("test_usbnic_quiet_after (%s)\n", name);
    run_us(2100000);
    quiet_gate_t g = {0};
    uint32_t t_ms = 0;
    send(op, ++seqn, args, n);
    uint8_t q = seqn;
    bool busy = tapster_core_active();              // update_busy() in the report callback
    uint64_t end_us = 0, landed_us = 0, t0 = now_us;
    while (!landed_us && now_us - t0 < 60000000ull) {
        bool go = quiet_gate_step(&g, tapster_core_quiet_wanted(), true, busy,
                                  tapster_core_quiet_break_ok, t_ms);
        if (go)
            landed_us = now_us;
        run_us(1000);                               // the app's task: poll, then update_busy()
        t_ms++;
        busy = tapster_core_active();
        if (!end_us && find(done_ev, q, 0) >= 0)
            end_us = now_us;
    }
    CHECK(end_us && landed_us, "no end (%llu) or no write (%llu)",
          (unsigned long long)end_us, (unsigned long long)landed_us);
    CHECK(landed_us >= end_us + 1900000, "write %.3f s after the end of the activity",
          ((double)landed_us - (double)end_us) / 1e6);
    CHECK(g.forced_n == 0, "forced");
}

// USBNIC: a fresh core with no HID client yet: no quiet wish from the start
// of uptime (the clock may be near 0), and a capped write is not vetoed for
// a report that never came. Own process: the core must be fresh.
static void test_usbnic_quiet_fresh(void)
{
    printf("test_usbnic_quiet_fresh\n");
    now_us = 0;
    tapster_core_init(&board);
    CHECK(!tapster_core_quiet_wanted(), "quiet wanted at 0 with no report");
    CHECK(tapster_core_quiet_break_ok(), "break refused at 0 with no report");
    run_us(1000000);
    CHECK(!tapster_core_quiet_wanted(), "quiet wanted at 1 s with no report");
    CHECK(tapster_core_quiet_break_ok(), "break refused at 1 s with no report");
    uint8_t a0[1] = {0};
    send(TP_CMD_GET_STATUS, 1, a0, 1);
    CHECK(tapster_core_quiet_wanted(), "no quiet after the first report");
    CHECK(!tapster_core_quiet_break_ok(), "break allowed right after the first report");
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "fresh") == 0) {
        test_usbnic_quiet_fresh();
        printf(failures ? "\n%d FAILURE(S)\n" : "\nall tests passed\n", failures);
        return failures ? 1 : 0;
    }
    tapster_core_init(&board);
    if (argc > 1 && strcmp(argv[1], "disarm") == 0) { // USBNIC: own process, as test_bootloader
        test_usbnic_disarm();
        printf(failures ? "\n%d FAILURE(S)\n" : "\nall tests passed\n", failures);
        return failures ? 1 : 0;
    }
    test_info();
    test_pulse_train();
    test_late_first_edge();
    test_time_tx();
    test_abort_and_limits();
    test_probe_mirror();
    init_case("from PLAYING", C_PLAYING, 0, 0);
    init_case("from PAUSED", C_PAUSED, 0, 1);
    init_case("from OFF", C_OFF, 1, 2);
    test_tip_init_failure();
    test_usbnic_active();
    test_usbnic_web();
    test_usbnic_host_timeout();
    test_usbnic_button_max_press();
    test_usbnic_quiet();
    init_busy_case("from OFF", C_OFF, 8000000);       // PLAY, ON, PLAY with settles and checks
    init_busy_case("from PAUSED", C_PAUSED, 3000000); // CHECK0, PLAY, settle, CHECK1
    init_busy_case("from PLAYING", C_PLAYING, 0);     // alive: done at the first check
    {
        uint8_t ti[1] = {0x01};
        reset(C_OFF);
        quiet_after_case("TIP_INIT from OFF", TP_CMD_TIP_INIT, ti, 1, TP_EV_INIT_DONE);
        uint8_t tr[6] = {0x01, 0xF4, 0x01, 0x10, 0x27, 10};   // 10 x 50 ms, period 1 s
        reset(C_PLAYING);
        quiet_after_case("10 x 50 ms every 1 s", TP_CMD_PULSE, tr, 6, TP_EV_PULSE_DONE);
    }
    test_bootloader();      // last: it leaves the core in its reboot state, as
                            // the real device has rebooted by then
    printf(failures ? "\n%d FAILURE(S)\n" : "\nall tests passed\n", failures);
    return failures ? 1 : 0;
}
