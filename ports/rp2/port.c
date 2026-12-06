/* SPDX-License-Identifier: Apache-2.0 */
/* rp2 port (RP2040, RP2350) on pico-sdk: usbnic/port.h. */
#include "usbnic/port.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hardware/flash.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/timer.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/binary_info.h"
#include "pico/bootrom.h"
#if PICO_RP2350
#include "boot/picobin.h"
#include "boot/picoboot_constants.h"
#endif
#include "pico/rand.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"

#include "usbnic_version.h"
#include "board.h"
#if !PICO_RP2350
#include "stage/stage_logic.h"
#endif

/* Identity in the image, for `picotool info -a <file.uf2>` (plan 7.1): the
 * core's "usbnic-id:" string (core/main.c) carries the same for any port. */
bi_decl(bi_program_name("usbnic-" USBNIC_APP_NAME))
bi_decl(bi_program_version_string(USBNIC_VERSION))
bi_decl(bi_program_build_date_string(USBNIC_SOURCE_DATE))
bi_decl(bi_program_build_attribute("app=" USBNIC_APP_NAME))
bi_decl(bi_program_build_attribute("board=" USBNIC_BOARD_NAME))
bi_decl(bi_program_build_attribute("chip=" USBNIC_CHIP_NAME))

#if PICO_RP2350
static boot_info_t boot_info;           /* how the ROM started us (read once) */
static bool boot_info_ok;
#endif
volatile bool g_port_core1_on;         /* port_core1.c: while set, flash writes refuse */
#define core1_on g_port_core1_on

static uint32_t power_init_us;
void port_power_init(void) {
    power_init_us = time_us_32();           /* the timer counts from the reset */
#ifdef USBNIC_BOARD_SMPS_MODE_PIN
    /* the board's buck-boost MODE pin high: PWM mode (see board.h) */
    gpio_init(USBNIC_BOARD_SMPS_MODE_PIN);
    gpio_put(USBNIC_BOARD_SMPS_MODE_PIN, 1);
    gpio_set_dir(USBNIC_BOARD_SMPS_MODE_PIN, GPIO_OUT);
#endif
}
const char *port_power_detail(void) {
#ifdef USBNIC_BOARD_SMPS_MODE_PIN
    static char s[64];
    snprintf(s, sizeof s, "regulator PWM mode (GPIO%u high) %lu us after the reset",
             (unsigned)USBNIC_BOARD_SMPS_MODE_PIN, (unsigned long)power_init_us);
    return s;
#else
    return "";
#endif
}

void port_init(void) {
#if PICO_RP2350
    boot_info_ok = rom_get_boot_info(&boot_info);
#endif
#if PROBE_UART_LOG
    stdio_uart_init();      /* UART0 on GP0 (TX) / GP1 (RX), 115200 8N1 */
#endif
}

uint32_t port_time_us(void) { return time_us_32(); }
/* The microsecond counter read in RAM (the SDK's time_us_64() is in flash,
 * and an XIP cache miss on the alarm path costs ~10 us). */
#define TIMER PICO_DEFAULT_TIMER_INSTANCE()
uint64_t USBNIC_RAMFUNC(port_time_us64)(void) {
    uint32_t hi = TIMER->timerawh, lo;
    for (;;) {
        lo = TIMER->timerawl;
        uint32_t hi2 = TIMER->timerawh;
        if (hi == hi2) break;
        hi = hi2;
    }
    return ((uint64_t)hi << 32) | lo;
}
uint32_t port_time_ms(void) { return to_ms_since_boot(get_absolute_time()); }

void port_unique_id(uint8_t id[8]) {
    pico_unique_board_id_t u;
    pico_get_unique_board_id(&u);
    memcpy(id, u.id, 8);
}

uint32_t port_random32(void) { return get_rand_32(); }

/* Read once, before the first watchdog_enable(). The watchdog's REASON is
 * cleared only at power-on / RUN. A reset through the watchdog is either a
 * timeout of a watchdog armed by watchdog_enable(), which leaves its mark in
 * scratch 4 (as watchdog_enable_caused_reboot() checks), or a requested reset
 * (watchdog_reboot(), the boot ROM's reboot calls: an update's restart, the
 * bootloader and back, a UF2 drop), which write scratch 4 themselves. */
#define SDK_WATCHDOG_NON_REBOOT_MAGIC 0x6ab73121u    /* hardware_watchdog/watchdog.c */
static const char *reset_reason;
const char *port_reset_reason(void) {
    if (!reset_reason)
        reset_reason = !watchdog_hw->reason ? "power-on/run"
                     : watchdog_hw->scratch[4] == SDK_WATCHDOG_NON_REBOOT_MAGIC ? "watchdog"
                     : "reset (requested)";
    return reset_reason;
}
#if PICO_RP2350
#include "hardware/structs/powman.h"
#endif
const char *port_reset_detail(void) {
#if PICO_RP2350
    /* tells a brown-out (BOR) or the RUN pin from a plain power-on (POR),
     * which port_reset_reason() reports alike */
    static char s[80];
    uint32_t r = powman_hw->chip_reset;
    snprintf(s, sizeof s, "chip_reset 0x%08lx%s%s%s%s%s", (unsigned long)r,
             r & POWMAN_CHIP_RESET_HAD_POR_BITS ? " POR" : "",
             r & POWMAN_CHIP_RESET_HAD_BOR_BITS ? " BOR (brown-out)" : "",
             r & POWMAN_CHIP_RESET_HAD_RUN_LOW_BITS ? " RUN-low" : "",
             r & POWMAN_CHIP_RESET_HAD_GLITCH_DETECT_BITS ? " glitch" : "",
             r & POWMAN_CHIP_RESET_HAD_RESCUE_BITS ? " rescue" : "");
    return s;
#else
    return "";
#endif
}
void port_watchdog_start(uint32_t timeout_ms) {
    port_reset_reason();
    watchdog_enable(timeout_ms, true);
}
void port_watchdog_feed(void) { watchdog_update(); }
/* watchdog scratch 0..1: the SDK and the boot ROM use 4..7 (reboot requests) */
uint32_t port_boot_mark(int i) { return i == 0 || i == 1 ? watchdog_hw->scratch[i] : 0; }
void port_boot_mark_set(int i, uint32_t v) { if (i == 0 || i == 1) watchdog_hw->scratch[i] = v; }

void port_reboot_to_bootloader(void) {
    reset_usb_boot(0, 0);
    for (;;) {}
}

uint32_t USBNIC_RAMFUNC(port_irq_save)(void) { return save_and_disable_interrupts(); }
void USBNIC_RAMFUNC(port_irq_restore)(uint32_t s) { restore_interrupts(s); }

/* ---- GPIO ---- */

void port_pin_output(unsigned pin, bool level) {
    gpio_init(pin);                     /* SIO, input, output latch 0 */
    gpio_disable_pulls(pin);
    gpio_put(pin, level);
    gpio_set_dir(pin, GPIO_OUT);
}

void port_pin_input(unsigned pin) {
    gpio_init(pin);
    gpio_disable_pulls(pin);
    gpio_put(pin, 0);                   /* an open-drain pin only ever drives low */
}

void USBNIC_RAMFUNC(port_pins_write)(uint32_t mask, uint32_t values) { gpio_put_masked(mask, values); }

void port_pin_open_drain(unsigned pin, bool low) {
    gpio_put(pin, 0);
    gpio_set_dir(pin, low ? GPIO_OUT : GPIO_IN);
}

bool USBNIC_RAMFUNC(port_pin_read)(unsigned pin) { return gpio_get(pin); }

port_pin_state_t port_pin_state(unsigned pin) {
    port_pin_state_t s = {
        .driven = gpio_get_function(pin) == GPIO_FUNC_SIO && gpio_get_dir(pin),
        .out = gpio_get_out_level(pin),
        .in = gpio_get(pin),
    };
    return s;
}

/* ---- one-shot alarm ----
 * One hardware alarm of the default timer, claimed from the SDK and then
 * driven through its registers with our own handler: the whole path (IRQ,
 * re-arm, cancel, clock) runs from RAM. The alarm compares the low 32 bits
 * of the counter, so a target is reached within ~71 min of arming. */
static int alarm_num = -1;
static port_alarm_cb_t alarm_cb;

static void USBNIC_RAMFUNC(alarm_irq)(void) {
    uint32_t bit = 1u << alarm_num;
    hw_clear_bits(&TIMER->intf, bit);   /* a forced interrupt (target already past) */
    TIMER->intr = bit;                  /* acknowledge */
    alarm_cb();
}

bool port_alarm_init(port_alarm_cb_t cb) {
    if (alarm_num >= 0) return false;
    int a = hardware_alarm_claim_unused(false);
    if (a < 0) return false;
    alarm_cb = cb;
    alarm_num = a;
    uint irq = hardware_alarm_get_irq_num((uint)a);
    irq_set_exclusive_handler(irq, alarm_irq);
    /* above USB (default priority): an edge must not wait for the USB
       handler moving network packets */
    irq_set_priority(irq, PICO_HIGHEST_IRQ_PRIORITY);
    hw_set_bits(&TIMER->inte, 1u << a);
    irq_set_enabled(irq, true);
    return true;
}

/* A callback must tolerate a spurious call: if the target is reached
 * between writing the alarm and the "already past" check, the alarm fires
 * and the interrupt is forced as well, so the callback runs twice. The
 * tapster core does (it re-reads the time and acts only on due edges). */
void USBNIC_RAMFUNC(port_alarm_arm)(uint64_t at_us) {
    uint32_t bit = 1u << alarm_num;
    TIMER->alarm[alarm_num] = (uint32_t)at_us;      /* arms it */
    if ((int64_t)(at_us - port_time_us64()) <= 0) { /* already past: may never match */
        TIMER->armed = bit;
        hw_set_bits(&TIMER->intf, bit);
    }
}

void USBNIC_RAMFUNC(port_alarm_cancel)(void) {
    uint32_t bit = 1u << alarm_num;
    TIMER->armed = bit;                 /* write 1 to disarm */
    hw_clear_bits(&TIMER->intf, bit);
    TIMER->intr = bit;
}
bool port_in_interrupt(void) { return __get_current_exception() != 0; }

void port_console_write(const char *s, size_t len) {
#if PROBE_UART_LOG
    fwrite(s, 1, len, stdout);   /* blocks ~7 ms per line at 115200: off by default */
#else
    (void)s; (void)len;
#endif
}

/* ---- flash layout ----
 * [boot | A | B | update record 8 KB | jobstore 56 KB | recorder 4 x 16 KB]
 * RP2040: boot = boot2 + the boot stage, 4 KB (ports/rp2/stage/); A and B
 *   956 KB each on 2 MB. Every image is linked for one of them.
 * RP2350: boot = the partition table, 8 KB: the boot ROM's two boot slots
 *   (4 KB each); A and B are its linked A/B partitions: 1980 KB each on 4 MB.
 *   The ROM maps the booted partition to XIP_BASE (address translation), so
 *   flash outside it is read through the untranslated alias (slot_read).
 *   ports/rp2/partition_table.json.in is the same table for picotool.
 * The recorder stays where phase 1 put it (the last 64 KB), so slots
 * written by older firmware remain readable. */
#define KB            1024u
#define RECORDER_SIZE (4 * 16 * KB)
#define JOBSTORE_SIZE (64 * KB)
#define FWREC_SIZE    (8 * KB)
#if PICO_RP2350
#define BOOT_SIZE     (8 * KB)
#define FLASH_READ_BASE XIP_NOCACHE_NOALLOC_NOTRANSLATE_BASE
#else
#define BOOT_SIZE     (4 * KB)
#define FLASH_READ_BASE XIP_BASE
#endif
#define IMAGE_SIZE    ((((PICO_FLASH_SIZE_BYTES - BOOT_SIZE - RECORDER_SIZE - JOBSTORE_SIZE) / 2) / (4 * KB)) * (4 * KB))

static const port_flash_layout_t layout = {
    .flash_size = PICO_FLASH_SIZE_BYTES,
    .erase_size = FLASH_SECTOR_SIZE,
    .write_size = FLASH_PAGE_SIZE,
    .boot       = {0, BOOT_SIZE},
    .image      = {BOOT_SIZE, IMAGE_SIZE},
    .image2     = {BOOT_SIZE + IMAGE_SIZE, IMAGE_SIZE},
    .fwrec      = {PICO_FLASH_SIZE_BYTES - RECORDER_SIZE - JOBSTORE_SIZE, FWREC_SIZE},
    .jobstore   = {PICO_FLASH_SIZE_BYTES - RECORDER_SIZE - JOBSTORE_SIZE + FWREC_SIZE, JOBSTORE_SIZE - FWREC_SIZE},
    .recorder   = {PICO_FLASH_SIZE_BYTES - RECORDER_SIZE, RECORDER_SIZE},
};
_Static_assert(BOOT_SIZE + 2 * IMAGE_SIZE + JOBSTORE_SIZE + RECORDER_SIZE <= PICO_FLASH_SIZE_BYTES, "flash layout");
_Static_assert(IMAGE_SIZE == USBNIC_IMAGE_KB * KB, "image slot differs from the budget in port_post.cmake");
_Static_assert(BOOT_SIZE == USBNIC_BOOT_KB * KB, "boot region differs from port_post.cmake");

const port_flash_layout_t *port_flash_layout(void) { return &layout; }

/* ---- recorder slots: 4 x 16 KB, memory-mapped for reading (XIP; on RP2350
 * through the untranslated, uncached alias: the translated window ends with
 * the booted partition, and a read past it is a bus fault) ---- */
#define SLOT_COUNT 4u
#define SLOT_SIZE  (16 * KB)

unsigned port_slot_count(void) { return SLOT_COUNT; }
uint32_t port_slot_size(void) { return SLOT_SIZE; }

static uint32_t slot_off(unsigned slot) { return layout.recorder.offset + slot * SLOT_SIZE; }

bool port_slot_erase_range(unsigned slot, uint32_t off, uint32_t len) {
    if (core1_on || slot >= SLOT_COUNT || off % FLASH_SECTOR_SIZE || len % FLASH_SECTOR_SIZE || off > SLOT_SIZE ||
        len > SLOT_SIZE - off)
        return false;
    /* one 4 KB sector at a time (~50 ms each, interrupts off, USB NAKs),
     * with interrupts back on in between so USB and timers catch up */
    for (uint32_t o = off; o < off + len; o += FLASH_SECTOR_SIZE) {
        uint32_t irq = save_and_disable_interrupts();
        flash_range_erase(slot_off(slot) + o, FLASH_SECTOR_SIZE);
        restore_interrupts(irq);
    }
    return true;
}

bool port_slot_erase(unsigned slot) { return port_slot_erase_range(slot, 0, SLOT_SIZE); }

bool port_slot_write(unsigned slot, uint32_t off, const void *data, size_t len) {
    if (core1_on || slot >= SLOT_COUNT || off % FLASH_PAGE_SIZE || len % FLASH_PAGE_SIZE || off + len > SLOT_SIZE)
        return false;
    uint32_t irq = save_and_disable_interrupts();
    flash_range_program(slot_off(slot) + off, data, len);
    restore_interrupts(irq);
    return true;
}

bool port_slot_read(unsigned slot, uint32_t off, void *buf, size_t len) {
    if (slot >= SLOT_COUNT || off > SLOT_SIZE || len > SLOT_SIZE - off) return false;
    memcpy(buf, (const uint8_t *)(FLASH_READ_BASE + slot_off(slot) + off), len);
    return true;
}

/* ---- raw flash (updater) ---- */

static bool overlaps(uint32_t off, uint32_t len, port_region_t r) {
    return r.size && off < r.offset + r.size && r.offset < off + len;
}

static bool flash_ok(uint32_t off, uint32_t len) {
    if (core1_on) return false;                     /* port.h: second core */
    if (off > PICO_FLASH_SIZE_BYTES || len > PICO_FLASH_SIZE_BYTES - off) return false;
    int run = port_fw_running();
    port_region_t own = run == 1 ? layout.image2 : layout.image;
    return !overlaps(off, len, layout.boot) && !overlaps(off, len, own);
}

bool port_flash_erase(uint32_t off, uint32_t len) {
    if (off % FLASH_SECTOR_SIZE || len % FLASH_SECTOR_SIZE || !flash_ok(off, len)) return false;
    for (uint32_t o = off; o < off + len; o += FLASH_SECTOR_SIZE) {
        uint32_t irq = save_and_disable_interrupts();
        flash_range_erase(o, FLASH_SECTOR_SIZE);
        restore_interrupts(irq);
    }
    return true;
}

bool port_flash_program(uint32_t off, const void *data, size_t len) {
    if (off % FLASH_PAGE_SIZE || len % FLASH_PAGE_SIZE || !flash_ok(off, (uint32_t)len)) return false;
    /* page by page: ~1 ms each with interrupts off */
    for (size_t o = 0; o < len; o += FLASH_PAGE_SIZE) {
        uint32_t irq = save_and_disable_interrupts();
        flash_range_program(off + o, (const uint8_t *)data + o, FLASH_PAGE_SIZE);
        restore_interrupts(irq);
    }
    return true;
}

bool port_flash_read(uint32_t off, void *buf, size_t len) {
    if (off > PICO_FLASH_SIZE_BYTES || len > PICO_FLASH_SIZE_BYTES - off) return false;
    memcpy(buf, (const uint8_t *)(FLASH_READ_BASE + off), len);
    return true;
}

/* ---- firmware slots ----
 * RP2350: the boot ROM's A/B partitions (partition table entries 0 and 1)
 * with "try before you buy" images; docs/architecture.md, "Firmware update".
 * RP2040: no update support yet (phase 6 step 5). */
#if PICO_RP2350
int port_fw_running(void) {
    if (!boot_info_ok || boot_info.partition < 0 || boot_info.partition > 1) return -1;
    return boot_info.partition;
}

uint32_t port_fw_payload_kind(int slot) { return slot == 0 || slot == 1 ? 1u : 0u; }

bool port_fw_on_trial(void) {
    return boot_info_ok && (boot_info.tbyb_and_update_info & BOOT_TBYB_AND_UPDATE_FLAG_BUY_PENDING);
}

uint32_t port_fw_boot_flags(void) { return boot_info_ok ? boot_info.tbyb_and_update_info : 0; }

bool port_fw_buy(void) {
    if (core1_on) return false;
    uint8_t *buf = malloc(FLASH_SECTOR_SIZE);      /* the ROM rewrites the image's first sector */
    if (!buf) return false;
    int rc = rom_explicit_buy(buf, FLASH_SECTOR_SIZE);
    free(buf);
    return rc == 0;
}

static uint32_t rd32(uint32_t off) { return *(const volatile uint32_t *)(FLASH_READ_BASE + off); }

/* The image's block loop (picobin, as tools/fwtool.py reads it): the first
 * block within the first 4 KB, then the links. The ROM boots the last
 * executable IMAGE_DEF in the loop; its TBYB flag says trial or bought. */
port_fw_slot_t port_fw_slot_state(int slot) {
    if (slot != 0 && slot != 1) return PORT_FW_EMPTY;
    uint32_t base = slot ? layout.image2.offset : layout.image.offset;
    uint32_t first = UINT32_MAX;
    for (uint32_t o = 0; o < FLASH_SECTOR_SIZE; o += 4)
        if (rd32(base + o) == PICOBIN_BLOCK_MARKER_START) { first = o; break; }
    if (first == UINT32_MAX) return PORT_FW_EMPTY;
    int32_t flags = -1;
    uint32_t b = first;
    for (int nb = 0; nb < 16; nb++) {
        uint32_t p = b + 4, link = 0;
        for (int items = 0;; items++) {
            if (items > 64 || p > IMAGE_SIZE - 12) return PORT_FW_EMPTY;
            uint32_t h = rd32(base + p), t = h & 0xff;
            if (t == PICOBIN_BLOCK_ITEM_2BS_LAST) {
                link = rd32(base + p + 4);
                if (rd32(base + p + 8) != PICOBIN_BLOCK_MARKER_END) return PORT_FW_EMPTY;
                break;
            }
            uint32_t size = (h >> 8) & (t & 0x80 ? 0xffff : 0xff);
            if (!size) return PORT_FW_EMPTY;
            if (t == PICOBIN_BLOCK_ITEM_1BS_IMAGE_TYPE &&
                ((h >> 16) & PICOBIN_IMAGE_TYPE_IMAGE_TYPE_BITS) == PICOBIN_IMAGE_TYPE_IMAGE_TYPE_EXE)
                flags = (int32_t)(h >> 16);
            p += 4 * size;
        }
        b += link;                                  /* signed offset, wraps */
        if (b == first) {
            if (flags < 0) return PORT_FW_EMPTY;
            return flags & PICOBIN_IMAGE_TYPE_EXE_TBYB_BITS ? PORT_FW_TRIAL : PORT_FW_BOUGHT;
        }
        if (b > IMAGE_SIZE - 4 || b % 4 || rd32(base + b) != PICOBIN_BLOCK_MARKER_START) return PORT_FW_EMPTY;
    }
    return PORT_FW_EMPTY;
}

/* rom_reboot returns only on an error (NO_RETURN_ON_SUCCESS) */
bool port_fw_boot_slot(int slot) {
    uint32_t off = slot ? layout.image2.offset : layout.image.offset;
    rom_reboot(REBOOT2_FLAG_REBOOT_TYPE_FLASH_UPDATE | REBOOT2_FLAG_NO_RETURN_ON_SUCCESS, 10, XIP_BASE + off, 0);
    return false;
}

void port_reboot(void) {
    rom_reboot(REBOOT2_FLAG_REBOOT_TYPE_NORMAL | REBOOT2_FLAG_NO_RETURN_ON_SUCCESS, 10, 0, 0);
    watchdog_reboot(0, 0, 10);                  /* the ROM call was refused */
    for (;;) {}
}
#else
/* RP2040: the boot stage (ports/rp2/stage/stage_logic.h) picks the slot:
 * a one-shot request in watchdog scratch 2/3 boots a slot on trial once,
 * otherwise the bought image (of two, the generation bought last). The buy
 * programs the generation into this image's own slot header. */
extern const stage_slot_hdr_t usbnic_slot_hdr;     /* ports/rp2/slot_hdr.c */

static uint32_t fw_slot_off(int slot) { return slot ? layout.image2.offset : layout.image.offset; }

static stage_slot_t fw_slot_read(int slot) {
    uint32_t xip = XIP_BASE + fw_slot_off(slot);
    const volatile uint32_t *vt = (const volatile uint32_t *)(uintptr_t)(xip + STAGE_HDR_SIZE);
    return stage_slot_read((const stage_slot_hdr_t *)(uintptr_t)xip, vt[0], vt[1], xip, IMAGE_SIZE);
}

int port_fw_running(void) {
    uint32_t link = (uint32_t)(uintptr_t)&usbnic_slot_hdr;
    return link == XIP_BASE + layout.image.offset ? 0 : link == XIP_BASE + layout.image2.offset ? 1 : -1;
}

uint32_t port_fw_payload_kind(int slot) { return slot == 0 ? 2u : slot == 1 ? 3u : 0u; }

bool port_fw_on_trial(void) {
    int run = port_fw_running();
    return run >= 0 && watchdog_hw->scratch[2] == STAGE_RAN_TRIAL + (uint32_t)run;
}

uint32_t port_fw_boot_flags(void) { return port_fw_on_trial() ? 0x01 : 0; }   /* as RP2350's "buy pending" */

port_fw_slot_t port_fw_slot_state(int slot) {
    if (slot != 0 && slot != 1) return PORT_FW_EMPTY;
    stage_slot_t s = fw_slot_read(slot);
    return !s.valid ? PORT_FW_EMPTY : s.bought ? PORT_FW_BOUGHT : PORT_FW_TRIAL;
}

bool port_fw_buy(void) {
    int run = port_fw_running();
    if (run < 0 || core1_on) return false;
    stage_slot_t other = fw_slot_read(run ^ 1);
    uint32_t gen = stage_next_gen(&other);
    uint8_t page[FLASH_PAGE_SIZE];
    memset(page, 0xff, sizeof page);        /* 0xff leaves a byte as it is */
    uint32_t w[2] = {gen, ~gen};
    memcpy(page + STAGE_BOUGHT_OFFSET, w, sizeof w);
    uint32_t irq = save_and_disable_interrupts();
    flash_range_program(fw_slot_off(run), page, sizeof page);
    restore_interrupts(irq);
    return port_fw_slot_state(run) == PORT_FW_BOUGHT;
}

/* never returns: the request, then a watchdog reset into the stage */
bool port_fw_boot_slot(int slot) {
    watchdog_hw->scratch[2] = STAGE_REQ_TRIAL + (uint32_t)(slot & 1);
    watchdog_hw->scratch[3] = ~watchdog_hw->scratch[2];
    watchdog_reboot(0, 0, 10);
    for (;;) {}
}

void port_reboot(void) {
    watchdog_reboot(0, 0, 10);
    for (;;) {}
}
#endif


#ifdef USBNIC_EXP_POWERLOG
/* experiment (CAN board bring-up): VBUS sense (GPIO24) at boot and on
 * change, VSYS/3 (GPIO29, ADC3) min/avg/max once a second, into the log */
#include "hardware/adc.h"
#include "logring.h"
void port_exp_task(void) {
    static bool init, vbus;
    static uint32_t next_ms, n, sum, mn = 0xFFFF, mx;
    if (!init) {
        init = true;
        gpio_init(24);
        gpio_set_dir(24, GPIO_IN);
        gpio_disable_pulls(24);
        adc_init();
        adc_gpio_init(29);
        adc_select_input(3);
        vbus = gpio_get(24);
        LOG("pwr: EXPERIMENT power log; vbus sense %d", vbus);
        next_ms = port_time_ms() + 1000;
    }
    if (gpio_get(24) != vbus) { vbus = !vbus; LOG("pwr: vbus sense now %d", vbus); }
    uint32_t r = adc_read();                       /* 12 bit, 3.3 V reference */
    n++; sum += r;
    if (r < mn) mn = r;
    if (r > mx) mx = r;
    if ((int32_t)(port_time_ms() - next_ms) >= 0) {
        /* VSYS = 3 x pin; mV = raw * 3 * 3300 / 4096 */
        LOG("pwr: vsys mV min %lu avg %lu max %lu (%lu samples)", (unsigned long)(mn * 9900u / 4096u),
            (unsigned long)(sum / n * 9900u / 4096u), (unsigned long)(mx * 9900u / 4096u), (unsigned long)n);
        n = sum = mx = 0; mn = 0xFFFF;
        next_ms += 1000;
    }
}
#endif
