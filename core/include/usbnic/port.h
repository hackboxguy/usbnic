/* SPDX-License-Identifier: Apache-2.0 */
/* Port API (plan section 5.2): what the core needs from a chip family.
 * Implemented once per port (ports/<port>/port.c). The core and apps call
 * nothing chip-specific except through this header (and TinyUSB/lwIP).
 *
 * Expected to change when the second port (STM32, phase 8) shows where the
 * boundary is wrong.
 */
#ifndef USBNIC_PORT_H
#define USBNIC_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- start-up ---- */
void port_init(void);                       /* clocks done by the SDK; console if enabled */

/* ---- time (monotonic since boot) ---- */
uint32_t port_time_us(void);                /* wraps after ~71 min: use differences */
uint64_t port_time_us64(void);
uint32_t port_time_ms(void);

/* ---- identity, randomness ---- */
void     port_unique_id(uint8_t id[8]);     /* stable per chip */
uint32_t port_random32(void);               /* hardware entropy, best effort */

/* ---- watchdog, reset ---- */
void        port_watchdog_start(uint32_t timeout_ms);
void        port_watchdog_feed(void);
const char *port_reset_reason(void);        /* "watchdog", "power-on/run", ... */
void        port_reboot_to_bootloader(void) __attribute__((noreturn));   /* UF2 / DFU */

/* ---- interrupts (short critical sections only) ---- */
uint32_t port_irq_save(void);
void     port_irq_restore(uint32_t state);
bool     port_in_interrupt(void);                /* running in an exception handler */

/* ---- console (optional debug UART) ---- */
void port_console_write(const char *s, size_t len);

/* ---- WS2812 LEDs (boards with capability WS2812) ----
 * The onboard status LED shows the link state (red/yellow/green/blue);
 * an app may take it over: on = show this colour, off = status again.
 * The link state still wins while the link is not up (not mounted: red
 * blink; no lease: yellow), so a dead link is always visible.
 * A strip on another pin is written from a buffer in the background
 * (rp2: PIO + DMA), so a write never blocks the main loop. */
void port_status_led_override(bool on, uint8_t r, uint8_t g, uint8_t b);
bool port_ws2812_strip_init(unsigned pin, unsigned max_leds);
bool port_ws2812_strip_busy(void);
/* n pixels, 3 bytes each (r, g, b); false while the previous frame is
 * still being sent (try again next pass) or n > max_leds. */
bool port_ws2812_strip_write(const uint8_t *rgb, unsigned n);

/* ---- flash layout ----
 * Every port describes its flash as a fixed table, so later features (a
 * second image for web-UI updates in phase 6, the job store in phase 7) have
 * their place from the start and never move the flight recorder. Offsets are
 * from the start of flash, aligned to erase_size. */
typedef struct { uint32_t offset, size; } port_region_t;
typedef struct {
    uint32_t      flash_size, erase_size, write_size;
    port_region_t image;            /* the running firmware (link-time checked) */
    port_region_t image2;           /* second image slot (phase 6: web-UI update) */
    port_region_t jobstore;         /* stored files / jobs (phase 7) */
    port_region_t recorder;         /* flight recorder slots */
} port_flash_layout_t;
const port_flash_layout_t *port_flash_layout(void);

/* ---- flight-recorder slots (inside layout.recorder) ----
 * Erase and write block interrupts on most chips (rp2: ~50 ms per 4 KB
 * erase, ~1 ms per 256 B page); the core schedules them (plan 5.5).
 * write: off and len multiples of write_size. */
unsigned port_slot_count(void);
uint32_t port_slot_size(void);
bool     port_slot_erase(unsigned slot);
bool     port_slot_write(unsigned slot, uint32_t off, const void *data, size_t len);
bool     port_slot_read(unsigned slot, uint32_t off, void *buf, size_t len);

#endif /* USBNIC_PORT_H */
