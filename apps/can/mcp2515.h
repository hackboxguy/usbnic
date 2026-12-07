/* SPDX-License-Identifier: Apache-2.0 */
/* MCP2515 (and compatible: XL2515) CAN controller driver. Pure logic over
 * a bus interface (one call = one chip-select-low transaction), so the
 * unit test runs it against a register model. In the firmware it runs on
 * the second core while the bus is open.
 *
 * Receive order. Both receive buffers are used with rollover (BUKT): a
 * frame goes to RXB1 only while RXB0 is full, so when both are full the
 * one in RXB0 is older. The driver reads RXB0, then reads the flags again
 * and, if RXB1 holds a frame, reads RXB1 at once (as Linux's mcp251x).
 * Frames leave in the order they arrived as long as no two frames arrive
 * between two back-to-back SPI transactions: the shortest frame takes
 * 47 us at 1 Mbit/s, a transaction a few us. (The unit test's register
 * model delivers at most one frame per transaction.)
 *
 * Transmit order. The controller sends the pending buffer with the highest
 * TXP priority first (on a tie, the highest buffer number). The driver
 * gives each new frame a priority strictly below every buffer still
 * pending: 3 when none is pending, else (lowest pending) - 1. When a
 * buffer with priority 0 is still pending, no new frame is loaded until it
 * has gone, even if other buffers are free: frames are never reordered.
 * In the worst case (a frame that is never acknowledged keeps its buffer)
 * at most three frames are in the controller and the queue in front of it
 * stalls; the app reports it (tx_stalled) and closing the bus aborts them.
 *
 * Transmit confirmation. The controller clears a buffer's TXREQ once its
 * frame has been sent and acknowledged; while it retries after errors, or
 * in bus-off, TXREQ stays set. (ABAT clears it too: mcp_abort_tx() forgets
 * the loaded frames, so an abort is never reported as sent.) The driver
 * keeps a copy of each loaded frame; mcp_tx_done() returns those whose
 * TXREQ is clear in a READ STATUS byte, in the order they were loaded, which
 * is the order on the bus (above). One READ STATUS serves both the
 * confirmations and the next load (mcp_tx_st()), so tracking costs no SPI
 * transaction during a burst. No TX interrupt: INT keeps meaning "a frame
 * waits". */
#ifndef MCP2515_H
#define MCP2515_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "can_frame.h"
#include "can_timing.h"

typedef struct {
    /* one transaction: n bytes out (tx) and in (rx, may be NULL) */
    void (*xfer)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t n);
    void (*delay_us)(void *ctx, uint32_t us);
    void *ctx;
} mcp_bus_t;

typedef enum {
    MCP_MODE_NORMAL = 0, MCP_MODE_SLEEP = 1, MCP_MODE_LOOPBACK = 2, MCP_MODE_LISTEN = 3, MCP_MODE_CONFIG = 4,
} mcp_mode_t;

typedef struct {
    uint8_t eflg, tec, rec;
    uint32_t rx_overflow;       /* frames the controller lost (RX0OVR/RX1OVR seen) */
} mcp_status_t;

typedef struct {
    mcp_bus_t bus;
    uint8_t prio[3];            /* TXP of each loaded buffer */
    can_frame_t loaded[3];      /* the frame in each loaded buffer, until confirmed sent */
    uint8_t loaded_mask;        /* buffers loaded and not yet confirmed (mcp_tx_done) */
    uint8_t load_seq[3], next_seq;   /* load order, for confirmations seen together */
    can_frame_t held;           /* RXB1's frame, read right after RXB0's */
    bool has_held;
    uint32_t rx_overflow;
#ifdef CAN_EXP_RXDIAG
    uint32_t ovr0, ovr1;        /* exp: RX0OVR, RX1OVR seen separately */
#endif
    uint8_t probe[3];           /* mcp_reset(): CANSTAT, CNF1 after 0x55, after 0xAA */
} mcp_t;

/* RESET, then check the chip answers (configuration mode, CNF1 reads back
 * what was written). false: no controller on the bus; m->probe then holds
 * what was read (CANSTAT, then CNF1 after writing 0x55 and 0xAA). */
bool mcp_reset(mcp_t *m);
/* In configuration mode: bit timing, both receive buffers take every frame
 * (filters off, rollover), receive interrupts on INT, flags cleared. */
bool mcp_configure(mcp_t *m, const can_timing_t *t);
/* request a mode and wait until CANSTAT shows it (false after ~10 ms) */
bool mcp_set_mode(mcp_t *m, mcp_mode_t mode);
mcp_mode_t mcp_mode(mcp_t *m);
/* abort every pending transmission (ABAT), wait for it */
void mcp_abort_tx(mcp_t *m);

/* one received frame into f (t_us left to the caller): true, or false if none */
bool mcp_rx(mcp_t *m, can_frame_t *f);
/* load f into a buffer under the transmit-order rule above: true, or
 * false if it has to wait */
bool mcp_tx(mcp_t *m, const can_frame_t *f);
/* the same with a READ STATUS byte the caller has (mcp_read_status()); call
 * mcp_tx_done() with that byte first if confirmations are wanted */
bool mcp_tx_st(mcp_t *m, uint8_t status, const can_frame_t *f);
/* READ STATUS: RX0IF, RX1IF, TXREQ0, TX0IF, TXREQ1, TX1IF, TXREQ2, TX2IF */
uint8_t mcp_read_status(mcp_t *m);
/* frames confirmed sent according to status (TXREQ clear on a loaded
 * buffer), oldest first, into out[0..2]: their count */
int mcp_tx_done(mcp_t *m, uint8_t status, can_frame_t out[3]);
/* buffers loaded and not yet sent (0..3) */
unsigned mcp_tx_pending(mcp_t *m);
/* a received frame waits in RXB0 or RXB1 (what drives INT low) */
bool mcp_rx_waiting(mcp_t *m);
/* error flags and counters; clears and counts receive overflows */
void mcp_status(mcp_t *m, mcp_status_t *st);

/* registers and instructions (data sheet section 11 and 12) */
#define MCP_RESET       0xC0
#define MCP_READ        0x03
#define MCP_WRITE       0x02
#define MCP_BITMOD      0x05
#define MCP_READ_STATUS 0xA0
#define MCP_READ_RXB0   0x90           /* READ RX BUFFER from RXB0SIDH */
#define MCP_READ_RXB1   0x94
#define MCP_LOAD_TXB0   0x40           /* LOAD TX BUFFER from TXB0SIDH */
#define MCP_RTS         0x80           /* | 1, 2, 4 */

#define MCP_CANSTAT     0x0E
#define MCP_CANCTRL     0x0F
#define MCP_TEC         0x1C
#define MCP_REC         0x1D
#define MCP_CNF3        0x28
#define MCP_CNF2        0x29
#define MCP_CNF1        0x2A
#define MCP_CANINTE     0x2B
#define MCP_CANINTF     0x2C
#define MCP_EFLG        0x2D
#define MCP_TXB0CTRL    0x30           /* TXB1 0x40, TXB2 0x50 */
#define MCP_RXB0CTRL    0x60
#define MCP_RXB1CTRL    0x70

#define MCP_EFLG_RX1OVR 0x80
#define MCP_EFLG_RX0OVR 0x40
#define MCP_EFLG_TXBO   0x20
#define MCP_EFLG_TXEP   0x10
#define MCP_EFLG_RXEP   0x08
#define MCP_EFLG_EWARN  0x01

#endif
