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

/* Functions on a tight interrupt path (an alarm callback and what it calls)
 * are defined as USBNIC_RAMFUNC(name): the port keeps them in RAM where
 * flash is slow. */
#if __has_include("usbnic_port_defs.h")
#include "usbnic_port_defs.h"
#endif
#ifndef USBNIC_RAMFUNC
#define USBNIC_RAMFUNC(name) name
#endif

/* ---- start-up ---- */
/* first thing in main(): board power settings (a regulator mode pin) */
void port_power_init(void);
const char *port_power_detail(void);        /* for the boot log; "" if nothing was set */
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
const char *port_reset_reason(void);        /* "power-on/run", "watchdog" (timeout), "reset (requested)" */
/* what the chip itself recorded about the last reset, for the boot log
 * (RP2350: POWMAN CHIP_RESET, e.g. "chip_reset 0x00010000 POR"); "" if none */
const char *port_reset_detail(void);
/* two words that survive a watchdog reset (not power-on): the firmware
 * update's boot check marks itself there, so a hang in it is seen next boot */
uint32_t    port_boot_mark(int i);          /* i: 0 or 1 */
void        port_boot_mark_set(int i, uint32_t v);
void        port_reboot_to_bootloader(void) __attribute__((noreturn));   /* UF2 / DFU */

/* ---- interrupts (short critical sections only) ---- */
uint32_t port_irq_save(void);
void     port_irq_restore(uint32_t state);
bool     port_in_interrupt(void);                /* running in an exception handler */

/* ---- GPIO (apps that drive pins themselves) ----
 * Pin numbers are the chip's GPIO numbers. The set-up calls are for init
 * (the app's early_init() puts its pins in their safe state before anything
 * slow). port_pins_write, port_pin_read and the time and interrupt calls
 * above are safe in an interrupt handler and kept in RAM. */
void port_pin_output(unsigned pin, bool level);           /* push-pull output at level */
void port_pin_input(unsigned pin);                        /* input, no pulls; output latch 0 */
void port_pins_write(uint32_t mask, uint32_t values);     /* push-pull outputs 0-31, same instant */
/* Open-drain line (a button): low = driven low, otherwise high-impedance.
 * Never drives high. The pin must have been set up with port_pin_input(). */
void port_pin_open_drain(unsigned pin, bool low);
bool port_pin_read(unsigned pin);
/* What a pin does right now, read back from the hardware (diagnostics,
 * safety checks): driven = output enabled by the CPU (GPIO function, output
 * direction); out = the level it drives when driven; in = the level on the pad. */
typedef struct { bool driven, out, in; } port_pin_state_t;
port_pin_state_t port_pin_state(unsigned pin);

/* ---- one-shot alarm (microsecond timer, interrupt callback) ----
 * cb runs in interrupt context: define it USBNIC_RAMFUNC, keep it short,
 * no LOG() (dropped there). One alarm per image. cb may be called once more
 * than armed (a target reached while arming): it must check what is due. */
typedef void (*port_alarm_cb_t)(void);
bool port_alarm_init(port_alarm_cb_t cb);   /* false if no hardware alarm is free */
void port_alarm_arm(uint64_t at_us);        /* port_time_us64() time; replaces the target;
                                               fires at once if already past */
void port_alarm_cancel(void);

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

/* ---- SPI master (boards with capability SPI; the app lists SPI in
 * USBNIC_APP_PORT_FEATURES, otherwise it is not linked) ----
 * Mode 0, 8-bit, MSB first, blocking. bus is the chip's SPI block; the
 * pins must belong to it (false otherwise). Chip select is a plain pin
 * (port_pin_output). Callable from the second core. */
bool port_spi_init(unsigned bus, uint32_t hz, unsigned sck, unsigned mosi, unsigned miso);
/* n bytes each way; tx NULL sends zeros, rx NULL discards */
void port_spi_xfer(unsigned bus, const uint8_t *tx, uint8_t *rx, size_t n);
void port_spi_deinit(unsigned bus);         /* its pins back to inputs */

/* ---- second core (the app lists CORE1 in USBNIC_APP_PORT_FEATURES) ----
 * An app may run one function on the second core (a controller that needs
 * a reply within microseconds). Flash cannot be written while it runs:
 * the code it executes is read from flash. Rule: the app stops the second
 * core before anything writes flash. It holds usbnic_set_busy() while the
 * core runs (no flight-recorder write, no update start, no buy), and its
 * shutdown() stops the core (before an update's first erase and before the
 * snapshot that precedes every reboot). The port's flash writes refuse
 * (return false) while the second core runs, as a last guard. */
bool port_core1_start(void (*fn)(void));    /* false: no second core, or it already runs */
void port_core1_stop(void);                 /* reset the second core: it stops at once */
bool port_core1_running(void);

/* ---- flash layout ----
 * Every port describes its flash as a fixed table, so later features (a
 * second image for web-UI updates in phase 6, the job store in phase 7) have
 * their place from the start and never move the flight recorder. Offsets are
 * from the start of flash (physical, never runtime addresses: on RP2350 the
 * running image is mapped to the start of the address space whichever slot
 * it is in), aligned to erase_size. */
typedef struct { uint32_t offset, size; } port_region_t;
typedef struct {
    uint32_t      flash_size, erase_size, write_size;
    port_region_t boot;             /* before the slots: partition table (RP2350); size 0 if none */
    port_region_t image;            /* image slot A (link-time checked) */
    port_region_t image2;           /* image slot B, same size (phase 6: web-UI update) */
    port_region_t fwrec;            /* firmware-update record (2 sectors); size 0 if none */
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
/* erase part of a slot: off and len multiples of layout.erase_size; lets
 * the caller spread a slot erase over main-loop passes */
bool     port_slot_erase_range(unsigned slot, uint32_t off, uint32_t len);
bool     port_slot_write(unsigned slot, uint32_t off, const void *data, size_t len);
bool     port_slot_read(unsigned slot, uint32_t off, void *buf, size_t len);

/* ---- raw flash (offsets from the start of flash, physical) ----
 * For the firmware updater: the other image slot and the update record.
 * Refused (false) outside flash, unaligned (erase: erase_size; program:
 * write_size), or touching the boot region or the running image's slot.
 * Erase runs sector by sector with interrupts back on in between. */
bool port_flash_erase(uint32_t off, uint32_t len);
bool port_flash_program(uint32_t off, const void *data, size_t len);
bool port_flash_read(uint32_t off, void *buf, size_t len);

/* ---- firmware slots (phase 6) ----
 * Slot 0 = layout.image (A), 1 = layout.image2 (B). */
int  port_fw_running(void);                 /* slot of the running image; -1: no update support */
uint32_t port_fw_payload_kind(int slot);    /* .fw payload kind for that slot (fw_header.h); 0 none */
/* The running image was started on trial: the boot ROM (RP2350 "try before
 * you buy") or the boot stage runs the other slot at the next reset unless
 * port_fw_buy() makes it permanent. */
bool port_fw_on_trial(void);
uint32_t port_fw_boot_flags(void);          /* RP2350: the ROM's tbyb_and_update_info (for the log); 0 */
bool port_fw_buy(void);
/* What the slot's image metadata says (not a hash check): */
typedef enum { PORT_FW_EMPTY, PORT_FW_TRIAL, PORT_FW_BOUGHT } port_fw_slot_t;
port_fw_slot_t port_fw_slot_state(int slot);
/* Reset into the image in slot: on trial if it is a trial image (RP2350:
 * FLASH_UPDATE boot; for a bought image the ROM erases the other slot's
 * first sector). */
bool port_fw_boot_slot(int slot);           /* returns (false) only if the reset was refused */
void port_reboot(void) __attribute__((noreturn));   /* plain reset, normal boot */

#endif /* USBNIC_PORT_H */
