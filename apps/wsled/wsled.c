/* SPDX-License-Identifier: Apache-2.0 */
/* wsled: WS2812 LEDs from the page.
 *
 * Pixel 0 is the board's onboard LED (taken over from the link-status
 * display while the LEDs are on). Boards with USBNIC_WSLED_STRIP_PIN also
 * drive an external strip of up to USBNIC_WSLED_STRIP_MAX LEDs there, all
 * pixels including 0. Everything is an action:
 *
 *   wsled.set   color=rrggbb brightness=0..255 pattern=solid|blink|breathe|rainbow|chase
 *               period=50..60000 (ms, one pattern cycle) count=1..max (LEDs)
 *               (every parameter optional; missing ones keep their value)
 *   wsled.off   all LEDs off, the onboard LED shows the link state again
 *
 * State in /api/info "app":{...}; frames are rendered every 20 ms in task().
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "usbnic/app.h"
#include "usbnic/port.h"

#ifdef USBNIC_WSLED_STRIP_PIN
#define MAX_LEDS USBNIC_WSLED_STRIP_MAX
#else
#define MAX_LEDS 1
#endif
#define FRAME_MS 20

typedef enum { P_SOLID, P_BLINK, P_BREATHE, P_RAINBOW, P_CHASE, P_COUNT } pattern_t;
static const char *const pattern_name[P_COUNT] = {"solid", "blink", "breathe", "rainbow", "chase"};

static struct {
    bool on, strip_ok, dirty;
    uint8_t rgb[3], brightness;
    pattern_t pattern;
    uint32_t period_ms, count;
    uint32_t t0_ms, last_ms, frames, sets;
    uint8_t px[3 * MAX_LEDS];               /* the frame as sent (brightness applied) */
} W = {.rgb = {255, 96, 0}, .brightness = 64, .pattern = P_SOLID, .period_ms = 2000, .count = 1};

/* ---- rendering ---- */

static void hue(uint32_t h, uint8_t out[3]) {    /* h: 0..1535 */
    uint8_t x = (uint8_t)(h & 255);
    switch ((h >> 8) % 6) {
    case 0: out[0] = 255;     out[1] = x;       out[2] = 0;       break;
    case 1: out[0] = 255 - x; out[1] = 255;     out[2] = 0;       break;
    case 2: out[0] = 0;       out[1] = 255;     out[2] = x;       break;
    case 3: out[0] = 0;       out[1] = 255 - x; out[2] = 255;     break;
    case 4: out[0] = x;       out[1] = 0;       out[2] = 255;     break;
    default: out[0] = 255;    out[1] = 0;       out[2] = 255 - x; break;
    }
}

static void render(uint32_t now) {
    uint32_t ph = ((now - W.t0_ms) % W.period_ms) * 1024u / W.period_ms;   /* 0..1023 */
    for (uint32_t i = 0; i < W.count; i++) {
        uint8_t c[3] = {W.rgb[0], W.rgb[1], W.rgb[2]};
        uint32_t level = 255;
        switch (W.pattern) {
        case P_SOLID:   break;
        case P_BLINK:   level = ph < 512 ? 255 : 0; break;
        case P_BREATHE: level = ph < 512 ? ph / 2 : (1023 - ph) / 2; break;
        case P_RAINBOW: hue((ph * 1536u / 1024u + i * 1536u / W.count) % 1536u, c); break;
        case P_CHASE:   level = (ph * W.count / 1024u == i) ? 255 : 0; break;
        default: break;
        }
        for (int k = 0; k < 3; k++)
            W.px[3 * i + k] = (uint8_t)((uint32_t)c[k] * level / 255u * W.brightness / 255u);
    }
}

static void show(void) {
    if (W.on) port_status_led_override(true, W.px[0], W.px[1], W.px[2]);
    else port_status_led_override(false, 0, 0, 0);
    if (W.strip_ok) {
        if (!W.on) memset(W.px, 0, sizeof W.px);
        /* busy (previous frame still going out): skip, the next pass retries */
        if (!port_ws2812_strip_write(W.px, W.on ? W.count : MAX_LEDS)) { W.dirty = true; return; }
    }
    W.dirty = false;
    W.frames++;
}

/* ---- actions ---- */

static bool parse_hex6(const char *s, uint8_t out[3]) {
    if (strlen(s) != 6) return false;
    for (int i = 0; i < 6; i++)
        if (!strchr("0123456789abcdefABCDEF", s[i])) return false;
    uint32_t v = (uint32_t)strtoul(s, NULL, 16);
    out[0] = (uint8_t)(v >> 16); out[1] = (uint8_t)(v >> 8); out[2] = (uint8_t)v;
    return true;
}

static bool parse_u32(const char *s, uint32_t lo, uint32_t hi, uint32_t *out) {
    char *end;
    if (!*s) return false;
    unsigned long v = strtoul(s, &end, 10);
    if (*end || v < lo || v > hi) return false;
    *out = (uint32_t)v;
    return true;
}

static int set_start(const usbnic_job_t *job) {
    char v[16];
    uint8_t rgb[3] = {W.rgb[0], W.rgb[1], W.rgb[2]};
    uint32_t bri = W.brightness, period = W.period_ms, count = W.count;
    pattern_t pat = W.pattern;
    /* validate everything first: a refused start changes nothing */
    if (usbnic_job_param(job, "color", v, sizeof v) && !parse_hex6(v, rgb)) return 400;
    if (usbnic_job_param(job, "brightness", v, sizeof v) && !parse_u32(v, 0, 255, &bri)) return 400;
    if (usbnic_job_param(job, "period", v, sizeof v) && !parse_u32(v, 50, 60000, &period)) return 400;
    if (usbnic_job_param(job, "count", v, sizeof v) && !parse_u32(v, 1, MAX_LEDS, &count)) return 400;
    if (usbnic_job_param(job, "pattern", v, sizeof v)) {
        int p = -1;
        for (int i = 0; i < P_COUNT; i++)
            if (strcmp(v, pattern_name[i]) == 0) p = i;
        if (p < 0) return 400;
        pat = (pattern_t)p;
    }
    memcpy(W.rgb, rgb, 3);
    W.brightness = (uint8_t)bri;
    W.period_ms = period;
    W.count = count;
    W.pattern = pat;
    W.on = true;
    W.t0_ms = port_time_ms();
    W.sets++;
    render(W.t0_ms);
    show();
    char msg[80];
    snprintf(msg, sizeof msg, "%s %02x%02x%02x, brightness %u, %lu LED%s, period %lu ms",
             pattern_name[pat], rgb[0], rgb[1], rgb[2], (unsigned)bri, (unsigned long)count,
             count == 1 ? "" : "s", (unsigned long)period);
    usbnic_action_done(true, msg);
    return 0;
}

static int off_start(const usbnic_job_t *job) {
    (void)job;
    W.on = false;
    show();
    usbnic_action_done(true, "off");
    return 0;
}

static const usbnic_action_t act_set = {
    .id = "wsled.set", .title = "Set LEDs (color=rrggbb&brightness=&pattern=&period=&count=)",
    .start = set_start,
};
static const usbnic_action_t act_off = {.id = "wsled.off", .title = "LEDs off", .start = off_start};

/* ---- the app ---- */

extern const usbnic_file_t wsled_files[];
extern const unsigned wsled_files_count;

static void wsled_init(void) {
    usbnic_http_static(wsled_files, wsled_files_count);
#ifdef USBNIC_WSLED_STRIP_PIN
    W.strip_ok = port_ws2812_strip_init(USBNIC_WSLED_STRIP_PIN, MAX_LEDS);
    if (W.strip_ok) port_ws2812_strip_write(W.px, MAX_LEDS);          /* all off */
#endif
    usbnic_action_register(&act_set);
    usbnic_action_register(&act_off);
}

static void wsled_task(void) {
    uint32_t now = port_time_ms();
    if (now - W.last_ms < FRAME_MS && !W.dirty) return;
    W.last_ms = now;
    if (W.on && W.pattern != P_SOLID) { render(now); show(); }
    else if (W.dirty) show();
}

static void wsled_shutdown(void) {
    W.on = false;
    show();
    for (uint32_t t0 = port_time_us(); port_ws2812_strip_busy() && port_time_us() - t0 < 10000;) {}
    if (W.strip_ok && W.dirty) port_ws2812_strip_write(W.px, MAX_LEDS);
    for (uint32_t t0 = port_time_us(); port_ws2812_strip_busy() && port_time_us() - t0 < 10000;) {}
}

static void wsled_info(json_t *j) {
    char c[8];
    json_bool(j, "on", W.on);
    snprintf(c, sizeof c, "%02x%02x%02x", W.rgb[0], W.rgb[1], W.rgb[2]);
    json_str(j, "color", c);
    json_u32(j, "brightness", W.brightness);
    json_str(j, "pattern", pattern_name[W.pattern]);
    json_u32(j, "period_ms", W.period_ms);
    json_u32(j, "count", W.count);
    json_u32(j, "max_leds", MAX_LEDS);
#ifdef USBNIC_WSLED_STRIP_PIN
    json_i32(j, "strip_pin", USBNIC_WSLED_STRIP_PIN);
#else
    json_i32(j, "strip_pin", -1);
#endif
    json_bool(j, "strip_ok", W.strip_ok);
    json_u32(j, "frames", W.frames);
    json_u32(j, "sets", W.sets);
    json_arr(j, "pixels");                     /* the current frame, up to 8 LEDs */
    for (uint32_t i = 0; i < (W.on ? W.count : 0) && i < 8; i++) {
        snprintf(c, sizeof c, "%02x%02x%02x", W.px[3 * i], W.px[3 * i + 1], W.px[3 * i + 2]);
        json_str(j, NULL, c);
    }
    json_arr_end(j);
}

const usbnic_app_t usbnic_app = {
    .name = "wsled",
    .init = wsled_init,
    .task = wsled_task,
    .shutdown = wsled_shutdown,
    .info_json = wsled_info,
};
