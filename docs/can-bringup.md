# CAN board bring-up (rp2350-can)

The checklist for the first session with the RP2350 CAN board: what to do, in
which order, and what each step proves. The `can` app and its pure parts are
unit-tested (`make test`); everything below is what only the hardware can
show. Steps 1–6 need the board alone, steps 7–10 a second CAN node.

Board facts (from the vendor schematic, confirmed on the first board on 2026-12-06): RP2350A, 4 MB
flash (P25Q32SH), MCP2515-compatible controller (XL2515) with a 16 MHz crystal
on SPI1 (SCK GP10, MOSI GP11, MISO GP12, CS GP9), INT on GP8 (active low), no
reset line, CLKOUT and RXnBF not connected, transceiver Rs to GND through
1 kΩ, termination by a DIP switch, a plain green LED on GP25.

Every pin can be overridden for a test build without editing the board file:
`make exp APP=can BOARD=rp2350-can EXP_TAG=int7 EXP_DEFS="USBNIC_CAN_INT=7"`.

## Before the session

- `make` and `make test` pass; `out/usbnic-can-rp2350-can-<version>.uf2` (install UF2) and `.fw` exist.
- Termination switch: on for steps 1–6 (one board, nothing attached, it does not matter) and as the bus needs later (exactly two terminations per bus).
- If a switchable USB power adapter is available for this board, put it behind one: power cuts in step 6 then need no hands.
- Nothing connected to the CAN terminals until step 7.
- Host USB controller deaths (seen on the Linux bench PC, an AMD xHCI controller): now and then, exactly 5 s after a device on the same hub disconnects (a usbnic board rebooting for a flash or an update, a power cut, a bootloader leaving), the kernel logs "xHCI host not responding to stop endpoint command", then "HC died", and re-creates the whole controller. 41 times in 504 disconnects over two days, with usbnic boards of every app, the ROM bootloader and the CANable. The 5 s is the kernel's timeout for that command, which cancels the vanished device's transfers; the controller itself stops answering. Nothing in our disconnect differs from an unplug, so nothing to fix on the device. It recovers by itself within seconds, but everything on the controller re-enumerates: a SocketCAN interface (`can0` of a second node) comes back DOWN with its bit rate unset, so check it after every flash or update (`ip -details link show can0`) and set it up again.

## 1. First contact: the bootloader (the owner holds BOOT)

The board arrives with other firmware or none. **Owner:** hold BOOT while
plugging the board in, release after a second. This is the only step that
needs BOOT, unless an image later fails to come up (then: BOOT again and
the install UF2).

- Expect a drive labelled `RP2350`; `INFO_UF2.TXT` names the chip and board ID.
- Proves: USB data lines, the chip family. If no drive appears: another cable or port first, then BOOT pressed before the plug goes in.

## 2. Install

`make flash UF2=out/usbnic-can-rp2350-can-<version>.uf2` (it waits for the
bootloader drive and copies the install UF2: partition table + slot A).

- Expect the drive to go away and, within ~5 s, a new network interface with a `10.2xx.yyy.2/30` address on this PC (`ip -4 addr`).
- The LED: blinking 1 Hz = USB not mounted; a short flash every second = no lease yet; steady = lease given; flicker = HTTP traffic. One 300 ms flash at boot.
- Proves: the flash is at least as large as the partition table assumes for slot A, the image boots from it, USB-NCM and DHCP work on this board, the LED is on GP25 (active high).
- **Board vanishes for about 17 s when idle** (seen on the first board): the device drops off USB with no traffic, after 2–80 s up, and comes back about 17 s later with `reset_reason` `power-on/run` and `boot: chip_reset 0x00010000 POR` in its log (no BOR or RUN-low bit). Cause: the 3V3 buck-boost in power-save mode (its MODE pin, GPIO23, has a 100k pull-down); VSYS, measured on ADC3, stayed at about 4.5 V up to each drop, so the regulator's output went, not its input. The boot ROM (pin low) was stable; our firmware drops at 4–6 times per 10 minutes with the pin low and not at all with it high. Fix: `USBNIC_BOARD_SMPS_MODE_PIN 23` in `boards/rp2350-can/board.h`, driven high (PWM mode) first thing in `main()`; the boot log says `boot: regulator PWM mode (GPIO23 high), timer at N us` (the timer count at the start of `main()`: about 4.1 ms after a requested reset; after a power-on it read 183 µs, which leaves out boot ROM time, so the true window from power-on is not measured). If drops come back, the experiment switches help: `USBNIC_EXP_POWERLOG=1` (VBUS sense and VSYS once a second in the log), `USBNIC_EXP_LED_OFF=1`, `CAN_EXP_NO_CONTROLLER=1`.
- If the interface never comes up: BOOT again, check that the drive still says RP2350 and copy the install UF2 once more. A wrong LED pin does not stop the network; a dark LED with a working link means `USBNIC_LED_PIN` (override it in a `make exp` build). Once any image runs, `/api/bb1.txt` holds the previous boot's log.

## 3. Core regression on the new board

`python3 tools/hosttest/hosttest.py --skip-throughput` (finds the device by itself), then the throughput once on a direct root port.

- Expect every core check to pass (the app-specific sections are probe's and tapster's and are skipped for `can`).
- Proves: the core on this board and flash chip: names, DNS, mDNS, HTTP, CSRF, the flight recorder (its slots are written), the page shell.

## 4. Second slot: firmware update

`python3 tools/fwupdate.py out/usbnic-can-rp2350-can-<version>.fw` (build a second version with a trivial change, or use the same file: an update to the same version works).

- Expect "updated" with the reset reason "reset (requested)", running from slot B.
- Proves: slot B, i.e. the whole 4 MB flash and the RP2350 partition table on this flash chip (P25Q32SH: the ROM's erase and program commands, the TBYB buy).
- If it fails at the erase or the buy: note the `why`, read `/api/bb1.txt`; the old image keeps running by design.

## 5. The controller answers

`curl -s http://<ip>/api/info | python3 -m json.tool` → `app`:

- `controller_ok: true`, `controller_probe: "8055aa"` (CANSTAT 80 = configuration mode after RESET; CNF1 reads back 55 and aa). The log (`/api/log`) says "can: controller answers".
- Proves: SPI1 on GP10/11/12, CS on GP9, the controller alive and clocked enough to answer register reads.
- If not, the log line says what was read:
  - `ffffff`: nothing drives MISO: CS pin, MISO pin, controller power. Try `USBNIC_CAN_CS` / `USBNIC_CAN_MISO` overrides (see the top of this page).
  - `000000`: MISO held low: no oscillator at the controller, or MOSI/SCK swapped.
  - something else, or values that change between boots: MISO floating (wrong pin, no pull) or a bad SPI mode; also try a slower clock: `EXP_DEFS="CAN_SPI_HZ=1000000"`.

## 6. Loopback: the whole path inside the board

On the page: mode **loopback**, 500 kbit/s, Open. The state line reads `OPEN · LOOPBACK · 500 kbit/s`. Then the slcan switch on.

slcan has no loopback command (python-can's start sends `C`, which would close the bus), so this step uses a plain socket:

```python
import socket, time
s = socket.create_connection(("<ip>", 3333)); s.settimeout(2)
s.sendall(b"Z1\r"); print(s.recv(64))                         # b'\r'
for i in range(1000):
    s.sendall(b"t%03X8%016X\r" % (i & 0x7FF, i))               # z\r back, then the frame
time.sleep(1); print(s.recv(65536)[:200])
```

- Expect every frame back once, in order, with a 4-digit ms timestamp after the data (`Z1`); `/api/info` `rx` = `tx` = 1000, every overflow counter 0, `tx_queued` 0.
- Also: extended (`T`), remote (`r`/`R`), DLC 0 and 8, ids 0x7FF and 0x1FFFFFFF; every rate S0–S8 (page: Close, rate, Open loopback).
- A burst: 20 000 frames as fast as the socket takes them at 1 Mbit/s: `overflow_ring` stays 0 while the client reads. With the network faster than the bus (since the raw TCP send stage, about 8500 frames/s, the bus full), loopback at 1M is at core 1's limit: every frame costs it both a transmit and a receive over SPI, and its passes reach about 300 µs, more than two frame times. Seen on the first board, 10 runs: half lost 1 or 2 frames (`rx` short of `tx`; the stop-and-wait client then waits for them and the run drops to about 3700 frames/s). `overflow_controller` counts in clean runs too: the XL2515 sets RX0OVR although rollover into RXB1 is on (RX1OVR, the flag of a real loss with rollover, never appeared, also not in the runs that lost frames; split by the exp build `CAN_EXP_RXDIAG`, which also logs core 1's longest pass at bus close). On a real bus a frame is either sent or received, so at most one SPI transfer per bus frame: 1M into the board, the bus full for 60 s, loses nothing (step 10). So: loopback at 1M full rate may lose a frame; at 500k and below, and on a real bus, nothing is lost. Not tried: running core 1's loop and the driver from RAM (its passes take about twice what the SPI bytes need).
- INT: core 1 reads the controller only when INT is low, and every 10 ms compares the pin with the controller's receive flags. `/api/info` `int_missed` (a frame waited, INT high) and `int_stuck` (INT low, nothing waited) both stay 0 with the right pin, at rest and during the burst. A wrong pin that floats high returns no frames at all; one that floats low still returns them but `int_stuck` climbs ~100 per second.
- Proves: INT on GP8, core 1 start and stop, the rings, TX order, timestamps, the receive order under load.
- Loopback does not depend on the crystal's frequency: the bit rate is proved only in step 7.

**Flash rule on hardware** (bus open in loopback):

- `tools/fwupdate.py <file>.fw` → refused, 409 "the app is busy"; `/api/info` `app_busy: true`; `bb_writes` does not grow while the bus is open.
- Close: `app_busy: false`; the update now works.
- Open again, then the System page's "reboot to bootloader" (or `POST /api/bootsel`): the RP2350 drive appears; after `make flash`, `/api/bb1.txt` shows "can: bus closed (shutdown)" before "boot: rebooting to the bootloader". (Owner: nothing to press, the reboot is by software.)
- Not repeated here: a trial that stays busy for 120 s. Opening the bus takes HTTP requests (the token first), and the first one lets the new image buy itself before the bus is open; the busy-trial path (shutdown before the record write) was verified with tapster, whose HID keep-alives are not HTTP.
- Optional with the switchable power adapter: power cuts with the bus open and frames flowing (`tools/powercut.py ... none`): the board comes back, closed.

## 7. Listen-only on a live bus (second node)

Connect CANH, CANL and GND to the second node (a USB-CAN adapter on a Linux PC is ideal: `candump`/`cangen`). Exactly two terminations on the bus. The second node alone on the bus sends at a known rate, e.g. 500 kbit/s: `cangen can1 -g 10`.

- python-can, listen-only (the page's line): `can.Bus(interface="slcan", channel="socket://<ip>:3333", bitrate=500000, listen_only=True)`; `bus.recv()` gets the frames.
- Expect the page `OPEN · LISTEN-ONLY`, frames counted, `tec`/`rec` 0.
- The second node sees no acknowledgement from us (listen-only never acks): alone with us on the bus, its own TEC rises and it goes error-passive. That proves listen-only really is silent.
- Wrong rate in listen-only (e.g. 250k against 500k): the other node is not disturbed. **Seen on the first board:** the XL2515 does not stay silent here (not compared with a real MCP2515 on the same bus); at 250k on a 500k bus it delivered a wrong frame for each one sent (`t123 2 1122` arrived as `T1124355E 2 1122`), whatever the receive-buffer mode (RXM 11 or 00 with open filters). So listen-only at a guessed rate is no way to find a bus's bit rate with this controller. In normal mode at a wrong rate it reports errors and delivers nothing (step 9).
- The other node keeps a frame nobody acknowledged and sends it again as soon as there is a receiver: a CANable (candleLight, `gs_usb`) kept its queue across `ip link set can0 down`/`up`. Before the next step, open the board in normal mode once so that it acknowledges them. `gs_usb` also has no `restart-ms` (bus-off needs `down`/`up`).
- Proves: the transceiver's receive side, the crystal (16 MHz: the rate matches), the bit timing, Rs to GND (high-speed mode).

Notes from the first session, for the test scripts:

- python-can's slcan opens the channel twice (`set_bitrate` ends with `O`/`L`, then `__init__` sends it again); the second answers BEL and the log says "slcan O refused: the bus is already open". Harmless; a Lawicel adapter answers the same.
- `z`/`Z` acknowledges a frame entering the 256-frame send queue, not leaving on the bus. While the queue is full, input waits (TCP slows the sender down; `tx_full_holds` counts the waits), so a sender faster than the bus loses nothing. Only if the queue stays full for 200 ms (no acknowledgement, bus-off) are frames answered BEL and dropped, so `C` and `F` still get through; python-can's `send()` and slcand ignore BEL.
- On the PC, read can0 while sending to it from the board: a CAN socket's default receive buffer holds only about 230 frames.

## 8. Normal mode, both directions

slcan `O` (python-can without `listen_only`), the same rate.

- From us: `bus.send()` frames of every kind; `candump` on the other side shows them in order. From the other side: `cangen` frames reach python-can.
- Every rate the second node supports (125k, 250k, 500k, 1M at least): no errors on either side, sample point 87.5 % (75 % at 1M).
- Order and load: `cangen -g 0 -I i` (increasing ids) at 1 Mbit/s for 60 s: no gaps, `overflow_controller` 0; note the frames per second and `rx_ring_max`.
- Proves: the transceiver's transmit side, acknowledgement, arbitration and the TXP order rule with a real bus.

## 9. Error cases

- Disconnect the second node while we send: the page says "frames are waiting, none went out for a second", TEC climbs to 128 (error passive) and stays there (no acknowledgement does not lead to bus-off); Close aborts the pending frames, `tx_queued` 0.
- Short CANH to CANL briefly while we send (or the other node at a wrong rate in normal mode): bus-off, `error_state: bus-off`; the controller recovers by itself after 128 × 11 recessive bits.
- The slcan client disconnects while it holds the bus open: the bus closes ("closed by the peer"); a bus opened from the page stays open.

## 10. SocketCAN on Linux

Switch slcan on (the page, or `can.slcan` `on=1`: it is off after every boot), then start socat and slcand together. slcand must follow within 30 s, or the silent-connection rule closes socat's connection and socat ends. slcand prefixes `/dev/` to a path that does not start with it, so give it the pty itself, not socat's link:

```
socat pty,link=/tmp/cantty,raw,echo=0 tcp:<ip>:3333 &
sleep 0.5
sudo slcand -o -c -s6 "$(readlink -f /tmp/cantty)" slcan0    # -s6 500k, -s8 1M
sudo ip link set slcan0 up
candump -L slcan0 &
cangen slcan0 -I i -L i -D i -n 300 -g 1       # also -e (extended), -R (RTR)
cansend slcan0 123#AABB
```

Tear-down: kill socat first (the bus closes, slcan0 goes away), then slcand (`sudo kill`; it stays on the dead pty otherwise). Killing only slcand does not release anything: socat keeps the pty open, so slcan0, the connection and the open bus stay. After a reset of the board (power, update) the chain notices only at its next frame (socat ends on the reset); kill slcand, switch slcan on again and restart both.

- Seen on the first board: slcand sends `C`, `S6`/`S8`, `O` (in one write) and frames; nothing is answered with BEL. Both ways at 500k and 1M, standard, extended and RTR frames arrive identical and in order; 60 s at 1M: into the PC the full bus (8254 frames/s), out of the PC 7738 frames/s with socat `nodelay` and 6172 without, none lost either way (the TX queue was full most of the time: input waited). The first firmware managed 1842 frames/s out of the PC (one segment per answer); the host chain alone moves about 46 000 frames/s.
- Proves: the slcan dialect against slcand and can-utils, the tear-down, and the input limit under tiny segments (with socat `nodelay` the earlier firmware stopped receiving altogether).

## Afterwards

- Record the results in `docs/architecture.md` (the verified table; replace "compile-only" for the `can` app and the board's status in the README).
- Anything that differed from the board facts above goes into `boards/rp2350-can/board.h` and its comment.
