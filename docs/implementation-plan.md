# usbnic: implementation plan

Status: revision 11, 2026-12-06. Review findings accepted by the owner are merged in (see §12).
Scope: turn the working `usbnic-probe` prototype (RP2040/RP2350) into a generic repository. It builds several apps (probe, wsled, jtag, multitool, can, …) for several boards (RP2040, RP2350, STM32, later perhaps SAMD) from one shared core.

---

## 1. Background: what the prototype proved

`usbnic-probe` is a throwaway diagnostic firmware. It checked whether a USB device that presents itself as a network adapter and serves its own web UI works on a **managed Windows PC with no driver install and no admin rights**.

| ID | Check | Result (RP2040 and RP2350, Windows 11 home PC + managed work PC with a corporate VPN client, Linux) |
|---|---|---|
| T1/T2 | Enumeration, in-box driver | pass: Windows `UsbNcm.sys` binds through an MS OS 2.0 descriptor (`WINNCM`), no prompt, no admin |
| T3 | Endpoint security | no block or popup |
| T4 | DHCP | lease within ~0.3 s of link-up |
| T5 | Route/DNS safety | default route unchanged. The VPN client "reconnects" on plug/unplug, and a plain USB-Ethernet dongle does the same |
| T6 | HTTP by IP | pass, Chrome and Edge |
| T7 | Proxy | pass (per-boot nonce check) |
| T8 | Names | `probe.usb` (own DNS) and `<host>.local` (mDNS, and answered over unicast DNS too) |
| T9 | Throughput | download 0.5–0.7 MB/s, upload 0.5 MB/s (with simulated 2 ms/KB device work) |
| T10 | CSRF | pass: per-boot token + Host + Origin check; cross-origin requests rejected or blocked |
| T11 | DNS leakage | the PC sends its general/corporate lookups to the device too. The device answers **REFUSED** (never NXDOMAIN, never forwards) |

Hard-won lessons that the core must keep (each cost a debugging round):

1. **Windows UsbNcm rejects `wNdpOutDivisor = 1`** (Code 10, `0xC0000483`) and accepts 4. TinyUSB's NCM class driver also STALLs requests the NCM spec makes mandatory. Both are fixed in a patched copy of TinyUSB 0.18's `ncm_device.c`.
2. Send the NCM "connected" notification again on **every** `SetInterface(alt 1)`, or the carrier stays down after the host driver re-attaches.
3. **Foreign DNS names get REFUSED**, not NXDOMAIN, so Windows falls back to its real DNS and never caches a negative answer from the device.
4. **TX must never drop a frame on a timeout.** The prototype first dropped a frame after 50 ms; each drop cost a ~3 s TCP retransmission. Final design: spin in `tud_task()` for up to 5 ms, then queue (24 slots; a frame is dropped only if the queue is full or USB goes away). Measured: pure main-loop draining halves bulk-IN throughput.
5. A flash **flight recorder** (log snapshots across reboots) was essential for debugging on a PC where the network never came up.
6. A software **reboot-to-bootloader** (token-protected `POST /api/bootsel`) makes flash/test cycles hands-free.
7. **NTB profile auto-fallback**: if Windows does not select data alt 1 within 2.5 s of `GetNtbParameters`, the device re-enumerates with the next NTB parameter profile.
8. **The USB IRQ path must run from RAM** on RP2040 (`PICO_RP2040_USB_FAST_IRQ=1`). Flash-cache misses halved bulk-IN speed.
9. **Flash writes block interrupts for 100–250 ms.** The flight recorder therefore writes only after 700 ms without SETUP packets, and at most 24 times per boot.

---

## 2. Goals and non-goals

**Goals**
- One core, many apps, many boards. Pick at build time: `make APP=<app> BOARD=<board>`.
- Every app inherits the proven behaviour above unchanged: driverless USB network on Windows and Linux (macOS is expected to work with its in-box NCM driver but is **untested**), DHCP, own DNS, mDNS, secure HTTP API, log, flight recorder, status LED, software BOOTSEL.
- An app declares the capabilities it needs, and the build rejects impossible combinations. All committed boards are **full** tier. A **lite** tier for small-RAM boards is only a feasibility spike (phase 8), not a goal.
- Reproducible builds: pinned dependencies, version stamp from the git hash and `SOURCE_DATE_EPOCH` (no `date`, `__DATE__` or `__TIME__` as in the prototype), and a CI build matrix.
- **Apache-2.0** licensed (decided 2026-12-05, replacing the initial GPL-2.0; see §7).

**Non-goals (for now)**
- HTTPS/TLS on the device. Browsers treat these local IPs as non-secure origins; CSRF/token is the protection model.
- USB high-speed (all candidate boards are full-speed).
- Being a general-purpose network stack/RTOS framework. Bare-metal main loop, cooperative tasks.
- Boards without a native USB device controller (e.g. classic Arduino Nano/ATmega328P). Such boards are out of scope.
- STM32F103 "Blue Pill" (20 KB RAM, USB and CAN can't run together, clone USB pull-up faults).
- RNDIS in the build matrix. The prototype's RNDIS+ECM variant is not migrated; it stays available in the prototype tree.
- ESP32-S2/S3 in this architecture. ESP-IDF brings FreeRTOS, its own lwIP and its own TinyUSB, which conflicts with the single TinyUSB submodule, `NO_SYS=1` and the bare-metal main loop. If it is ever done, it is a separate port architecture with its own plan.

---

## 3. Board support and tiers

| Tier | Criteria | Features | Candidate boards |
|---|---|---|---|
| **full** | fits the RAM budget below, ≥ 512 KB flash | everything: full web UI, several TCP connections, streaming channel, flight recorder | RP2040 (Waveshare RP2040-Zero), RP2350 (nologo RP2350 USB-A stick, Waveshare RP2350-Zero), STM32F411 "Black Pill" (128 KB RAM), STM32G4 with ≥ 128 KB RAM (CAN-FD) |
| **lite** (spike only) | ~32 KB RAM | small page, 1–2 TCP connections, small lwIP heap, reduced log; throughput expectations lower | XIAO SAMD21 (32 KB) |

**RAM budget.** The prototype's NCM image uses **114 KB of `.bss`** on both chips (measured with `arm-none-eabi-size`). That fits RP2040 (264 KB) and RP2350 (520 KB) but not a 128 KB STM32 once an app is added. The main users:

| User | Prototype | Full-tier target |
|---|---|---|
| lwIP heap (`MEM_SIZE`) | 32 KB | 16 KB |
| pbuf pool (16 × ~1.5 KB) | ~24 KB | ~12 KB (8 buffers) |
| log ring | 16 KB | 8 KB |
| flight-recorder staging buffer | 16 KB | 0 (write page by page from the log ring) |
| NTB buffers (4 × 3200 B) | ~13 KB | ~13 KB (the profiles need them) |
| everything else (stacks, TinyUSB, stats, RAM-resident code) | ~13 KB | ~13 KB |
| **Core total** | **~114 KB** | **≤ 64 KB**, leaving ≥ 48 KB for the app on a 128 KB part |

**Measured after the phase 2 diet (2026-12-05):** static RAM 76 KB on both rp2 chips (limit in the link-time check: 80 KB core + 8 KB app), plus a C heap peak of 12 KB. `MEM_SIZE` is 20 KB, not 16: with a smaller TCP send buffer the download fell to 412 KB/s. On a 128 KB part that leaves about 40 KB for the app, not 48. Accepted; the 64 KB figure above was the estimate. Further cuts for the STM32 port are per-board settings (phase 8).

The targets are starting values. The RAM diet happens in phase 2 on rp2, where the throughput numbers can be re-measured after each cut. rp2 boards may keep larger values through per-board configuration.

Board-specific caveats recorded up front:
- **STM32F4 Black Pill**: only the **F411** (128 KB RAM, 512 KB flash) is a target. The F401 variants have 64–96 KB RAM and are out. Verify the exact figures against the datasheet when the port starts.
- **STM32F4 flash**: the sectors at the end of flash are much larger than the prototype's 16 KB recorder slots, so the flight-recorder layout is defined by the port (§5.2).
- **SAMD21**: 32 KB RAM. Whether NCM's NTB buffers + lwIP fit must be measured first, so it's a feasibility spike, not a promise.
- **RP2040/RP2350**: reference platform. Each chip family has one reference board; other boards of the family are config-only.

**Handheld candidates (phase 7).** Boards with a display, for use without a PC. Details are from the vendors' descriptions and must be checked on the real boards before the board files are written.

| Board | Chip | Has | Lacks |
|---|---|---|---|
| LilyGo T-Display RP2040 | RP2040 | 240×135 LCD, two buttons, battery connector with charger | SD slot; less RAM (text UI drawn directly, no full frame buffer) |
| Waveshare RP2350-GEEK | RP2350 | 240×135 LCD, microSD slot, case, USB-A plug | user buttons (only BOOT: single-button menu); few exposed pins (about six) |

An optional **carrier board** (owner's design) can take either dongle and add what it lacks: buttons, target connectors (JTAG, UART, I2C, SPI), level shifting and input protection, battery supply. A dongle on a carrier is its own board file (e.g. `rp2350-geek-carrier`), because the pin map and capabilities differ.

Each board is a single description file (`boards/<name>/board.cmake` + `board.h`) with: chip/port, RAM/flash size and RAM budget overrides, LED type and pin (WS2812, plain GPIO, none), BOOTSEL/DFU method, available peripherals (capabilities such as `PIO`, `CAN`, `FDCAN`, `I2C`, `SPI`, and for handheld use `DISPLAY`, `BUTTONS`, `SDCARD`, `BATTERY`).

---

## 4. Repository layout

```
usbnic/
├── LICENSE                     Apache-2.0
├── README.md
├── Makefile                    front-end: APP= BOARD= targets, matrix, flash, clean
├── CMakeLists.txt              top level: picks port toolchain, core, app, board
├── cmake/                      helpers: board/app requirement matching, version stamping
├── core/
│   ├── usb/                    descriptors (NCM), MS OS 2.0, patched ncm_device.c (MIT, kept separate)
│   ├── net/                    netif glue (TX spin+queue, RX), DHCP server, own DNS, mDNS setup
│   ├── http/                   HTTP server (see §5.4): route table, JSON helpers, token/Host/Origin guard, static files
│   ├── ws/                     (phase 3) minimal WebSocket endpoint for streaming
│   ├── diag/                   log ring, stats, USB trace, flight recorder (storage via port API)
│   ├── ui/                     shared web assets: base CSS/JS, info/log/flash widgets
│   ├── hmi/                    (phase 7) handheld mode: menu, display text, buttons, job store
│   └── include/usbnic/         public headers: app.h, port.h, board.h, log.h, http.h
├── ports/
│   ├── rp2/                    pico-sdk: RP2040 + RP2350 (PIO WS2812, flash, unique ID, reset_usb_boot)
│   ├── stm32/                  (phase 8) TinyUSB + CMSIS/LL, DFU bootloader entry
│   ├── samd/                   (phase 8/9) TinyUSB + CMSIS, UF2 bootloader entry
├── boards/
│   ├── rp2040-zero/
│   ├── rp2350-nologo-usb/
│   └── …
├── apps/
│   ├── probe/                  the current diagnostics app (reference + regression test)
│   ├── wsled/                  WS2812 strip control (first "real" app, proves the app API)
│   ├── jtag/                   XVC server, SVF player + web UI (phase 4)
│   ├── multitool/              UART, I2C, SPI (+ flash programmer), GPIO/PWM/ADC in one image (phase 5)
│   └── can/                    slcan/cannelloni over TCP + web UI (phase 9)
├── third_party/                git submodules, pinned: tinyusb, lwip, pico-sdk (see §7)
├── tools/
│   ├── flash.sh                front-end: reads the board from /api/info, software BOOTSEL, calls ports/<port>/flash.sh
│   ├── hosttest/               Linux host regression test (Python): DHCP, DNS, mDNS, HTTP, CSRF, throughput
│   ├── unittest/               native (host-compiled) unit tests for pure-logic core code, run in CI
│   ├── win-diag.ps1            read-only Windows diagnostics
│   └── ncm_ctrl_test.c         libusb NCM control-request test
└── docs/
    ├── implementation-plan.md  (this file)
    ├── architecture.md         core/port/app boundaries, main loop, memory budgets
    ├── windows-notes.md        lesson log (§1) with evidence
    └── apps/<app>.md
```

Each app folder contains `app.c` (+ headers), `www/` (pages, merged with `core/ui`), and `app.cmake`. `app.cmake` declares: USB product string, hostname prefix, required capabilities, and its RAM need. All apps share one PID as long as they use the same USB descriptor layout (§7.1).

---

## 5. Interfaces

### 5.1 App API (`core/include/usbnic/app.h`), sketch

```c
typedef struct {
    const char *name;            /* "jtag" */
    const char *hostname_prefix; /* "jtag" -> jtag-44ea.local, jtag-44ea.usb */
    void (*init)(void);          /* after core is up */
    void (*task)(void);          /* called every main-loop pass; must not block > ~1 ms */
    void (*on_net)(usbnic_net_state_t s);  /* DOWN, USB_MOUNTED, LINK_UP, LEASED (below) */
    void (*shutdown)(void);      /* before reboot / reboot-to-bootloader: release pins, leave the bus */
    void (*info_json)(json_t *); /* adds app fields to /api/info */
} usbnic_app_t;

/* HTTP. Every request (GET and POST) passes the Host allow-list first.
 * POST routes also pass the token + Origin guard before any handler runs. */
void usbnic_http_get (const char *path, usbnic_get_fn fn);

/* POST bodies are streamed, never buffered by the core. on_data may consume
 * less than it is given; the core then holds the TCP window closed until the
 * app calls usbnic_http_post_resume(). Small JSON bodies use a helper that
 * collects up to max_body bytes and calls one function. */
typedef struct {
    int    (*begin)(usbnic_req_t *r, uint32_t content_len);   /* <0 = reject */
    size_t (*data) (usbnic_req_t *r, const void *p, size_t len);
    void   (*end)  (usbnic_req_t *r, bool complete);           /* sends the response */
} usbnic_post_ops_t;
void usbnic_http_post(const char *path, const usbnic_post_ops_t *ops, uint32_t max_body);
void usbnic_http_post_resume(usbnic_req_t *r);

/* Raw TCP service on the USB netif only (e.g. XVC :2542, slcan :3333).
 * Off after every boot until enabled from the page (§6). The core closes any
 * connection whose first bytes look like an HTTP request (§6). ops has
 * accept / recv / writable / closed callbacks. */
int    usbnic_tcp_service(const char *name, uint16_t port, const usbnic_tcp_ops_t *ops);  /* registered off */
bool   usbnic_tcp_enable(int svc, bool on);          /* from a token-guarded action */
size_t usbnic_tcp_send(usbnic_conn_t *c, const void *data, size_t len);  /* bytes accepted */

/* Streaming to the page (phase 3). Returns bytes accepted (0 = try again
 * after the on_writable callback). The app decides whether to drop or wait. */
size_t usbnic_ws_send(int ch, const void *data, size_t len);
void   usbnic_ws_on_writable(int ch, void (*fn)(int ch));

/* Actions: everything a user can trigger in an app is registered once as an
 * action. The web page (POST /api/action/<id>, token-guarded), scripts and
 * the handheld menu (phase 7) all call the same entry. No app feature is
 * implemented only inside a page handler. */
typedef struct {
    const char *id;              /* "jtag.play_svf", "uart.capture" */
    const char *title;           /* shown in the page and in the handheld menu */
    uint32_t    flags;           /* USBNIC_ACT_WRITES_TARGET, USBNIC_ACT_NEEDS_SOURCE, ... */
    int  (*start)(const usbnic_job_t *job);   /* job = parameters + optional data source */
    void (*cancel)(void);
} usbnic_action_t;
void usbnic_action_register(const usbnic_action_t *a);
/* Long actions run in task() and report through these; the page and the
 * display both render them. */
void usbnic_action_progress(uint8_t percent, const char *step);
void usbnic_action_done(bool pass, const char *message);

/* The app tells the core it is doing time-critical work. While busy, the
 * core does not write flash (flight recorder) -- see §5.5. */
void usbnic_set_busy(bool busy);
```

Network states passed to `on_net`: `DOWN` (unplugged or suspended), `USB_MOUNTED` (configured), `LINK_UP` (host selected NCM data alt 1), `LEASED` (host took its DHCP address; the page is reachable).

An action reads its bulk data (an SVF file, a flash image) through a **data source** interface, not from an HTTP request directly. In phases 2–5 the only source is the streamed upload. Phase 7 adds a file on the SD card or in flash, without changes to the apps.

**No persistent settings store for now.** Nothing before phase 7 (handheld mode) needs one: raw services are off after every boot, and hostnames are derived from the unique ID. A small key/value store in flash is added only when a feature needs it (e.g. user-set hostnames).

### 5.2 Port API (`core/include/usbnic/port.h`)

Each chip family implements: clock/USB init, monotonic µs/ms time, unique ID, true RNG (or best effort), watchdog, reboot and reboot-to-bootloader, flight-recorder storage (below), status LED driver, critical section. The rp2 port wraps pico-sdk. The second port (STM32 or SAMD) will show where this boundary is wrong. Revising it then is expected and budgeted (phase 8).

**Flight-recorder storage is defined by the port, not the core.** The prototype reads slots straight through `XIP_BASE` and assumes four 16 KB erasable slots at the end of flash. Neither holds on STM32 (large end sectors) or on parts without memory-mapped flash. The port API is therefore slot-based: `slot_count()`, `slot_size()`, `slot_erase(n)`, `slot_write(n, off, data, len)`, `slot_read(n, off, buf, len)`. The port also reports how long an erase blocks interrupts, so the core can schedule it (§5.5).

### 5.3 Build interface

```sh
make APP=probe BOARD=rp2350-nologo-usb        # one image
make APP=probe                                # all boards the app supports
make all                                      # full app × board matrix (CI)
make flash APP=jtag [BOARD=…]                 # find the board, software BOOTSEL, flash
make list                                     # supported app/board combinations
make clean
```
Output: `out/usbnic-<app>-<board>-<version>.{uf2,bin,elf}`. Build dirs: `build/<app>-<board>/`. CMake does the work underneath, and the Makefile is a thin front-end. Requirement matching happens at configure time: a combination is rejected with a clear message if the board lacks a capability or the RAM budget.

**Flashing.** The bootloader only identifies the chip, and two RP2350 boards share one drive label. So `make flash` reads `board` from the running firmware's `/api/info` before it requests BOOTSEL, and refuses an image built for another board. If no firmware answers (first flash, bricked image), `BOARD=` is required. The device address is found from the USB network interface, not hard-coded. The actual write is port-specific (`ports/<port>/flash.sh`: UF2 drive copy on rp2, `dfu-util` on STM32).

### 5.4 HTTP server: decision needed at the start of phase 2

The prototype uses lwIP's `httpd`. Three planned features don't fit it:

| Feature | Problem with stock `httpd` |
|---|---|
| Host allow-list on GET (§6) | `fs_open_custom()` receives only the file name. GET handlers never see request headers |
| WebSocket (phase 3) | no upgrade path |
| Route table with streamed POST bodies | one POST at a time, tracked in one global struct; the response is chosen by rewriting a URI |

Two options, decided by a short spike **before the app API is frozen**:

- **A. Own minimal HTTP/1.1 server** on the lwIP raw TCP API in `core/http/`: request-line and header parser, route table, static files from a generated table, streamed bodies, WebSocket upgrade. It replaces SSI with a same-origin `GET /api/session` (token, hostname) behind the Host check. **Proposed.** It removes the workarounds, and its parser is pure logic that the native unit tests cover.
- **B. Patched copy of `httpd.c`** (BSD-3), with a header hook for GET and an upgrade hook. Less new code at first, but it's a second patched third-party file to carry.

Spike acceptance: page load, `/api/info`, the CSRF matrix, and download/upload throughput not worse than the prototype.

### 5.5 Timing and concurrency model

The prototype's core is not real-time, and apps must be designed around that:

| Core behaviour | Worst case |
|---|---|
| TX path spins in `tud_task()` when the NTBs are busy | 5 ms per frame |
| Flight-recorder flash erase + program, interrupts off | 100–250 ms |

Rules:
- **`task()` latency is not guaranteed.** Expect gaps of several ms. Anything with tighter timing runs in an interrupt handler or in hardware (PIO, timer, DMA, the CAN controller's FIFO) and passes data to `task()` through a lock-free ring buffer.
- **App interrupt handlers** may not call lwIP, HTTP, WS or log functions. They only touch their own ring buffers.
- **Flash writes are suppressed while the app is busy** (`usbnic_set_busy(true)`), e.g. during a JTAG shift or while the CAN bus is open. Pending snapshots are written when the app goes idle. The recorder's value is in the first 60 s after plug-in, before an app is busy, so little is lost.
- **rp2 core 1 belongs to the app.** The core never uses it. An app that uses core 1 must keep its core-1 code and data in RAM, and the port parks core 1 during flash writes (pico-sdk `multicore_lockout`).
- **Watchdog:** the core feeds it once per main-loop pass (2 s timeout). A stuck `task()` resets the device, and the reset reason shows in the log.

---

## 6. Security model (carried over, then hardened)

- No CORS headers ever. A per-boot 128-bit token is embedded in the page. Every state-changing request is a POST that must carry `X-Probe-Token` (to be renamed `X-Usbnic-Token`) **and** an allowed `Host` **and** (if present) an allowed `Origin`. This also defeats DNS rebinding.
- **New:** apply the Host allow-list to GET requests too, so a rebinding page cannot read `/api/info` or app data. This needs the HTTP server decision in §5.4.
- Raw TCP services (XVC, slcan) are only reachable over the USB link from the attached PC. They are documented as "any local process can connect". Each app can turn them on or off from the page. They are **off after every boot** until enabled from the page; the state is not persisted (owner decision: no settings store just for this).
- **New: raw TCP services reject browsers.** A web page can send a blind cross-origin POST to `http://<device>:3333/`. slcan is line-based ASCII, so a body line such as `t1232AABB\r` would be executed as "transmit this CAN frame" after the HTTP header lines are skipped as garbage. So `usbnic_tcp_service()` and `usbnic_tcp_enable()` (built with the `can` app) inspects the first bytes of every connection and closes it if they look like an HTTP request (`GET `, `POST `, `PUT `, `HEAD `, `OPTIONS `, …). App protocols must also close the connection on the first malformed command and never resynchronise on garbage.
- DNS: answer own names only, REFUSED otherwise. Never forward. DHCP never offers a router (no default route).
- BOOTSEL/reboot endpoints are token-protected. The UI shows the token nowhere; the page reads it from the SSI-embedded value (or from same-origin `GET /api/session` with option A in §5.4).

---

## 7. Dependencies, pinning, licensing hygiene

| Component | Version (prototype) | License | Plan |
|---|---|---|---|
| pico-sdk | 2.3.1 | BSD-3 | submodule under `third_party/pico-sdk` (shallow), or `PICO_SDK_PATH` override. Removes the prototype's hard-coded path |
| TinyUSB | 0.18.0 (from pico-sdk) | MIT | **one** submodule used by all ports. pico-sdk pointed at it via `PICO_TINYUSB_PATH` |
| lwIP | 2.2.1 (`77dcd25`) | BSD-3 | submodule |
| patched `ncm_device.c` | from TinyUSB 0.18 | MIT | kept as a separate file with the original MIT header and `PROBE`/`USBNIC` change markers. **Upstream the divisor and mandatory-request fixes to TinyUSB**, then shrink the patch. Also upstream the NTB validation bounds fixes found in phase 1 (`core/usb/ntb_validate.c`). Check first what newer TinyUSB releases already fix |
| `dhserver.c` (TinyUSB lib/networking) | — | MIT | used as is |

### 7.1 USB IDs and names (decided)

- **VID/PID from pid.codes** (open-source hardware, any MCU). Raspberry Pi's PID program only covers RP chips. Until the PID is granted, development builds keep the test VID `0xCAFE`. Owner decision (2026-12-05): the test ID stays through phase 2 and its Windows retest; the pid.codes application is filed later, and the ID change then gets its own managed-PC run.
- **One PID for the NCM descriptor layout**, shared by all apps. The app shows in the product string, the version in `bcdDevice`. A new PID is requested only when an app changes the descriptor layout (e.g. adds a CDC-ACM interface).
- The IDs, manufacturer string and product strings are fixed **in phase 2**, followed by one managed-PC retest, because endpoint-security rules are often VID-based.
- Prototype leftovers to replace at the same time: manufacturer `hackboxguy-probe`, hostname `fpga-probe-xxxx`, and the TinyUSB example GUID in the MS OS 2.0 `DeviceInterfaceGUIDs` property (not needed for `WINNCM`; removing it changes a proven descriptor, so it's part of the same retest).

### 7.2 Network addressing (decided)

The prototype defaults to a fixed `192.168.7.1/24`. Two usbnic devices on one PC (e.g. `jtag` and `can`) would then collide. The generic firmware uses the prototype's other scheme by default: a `/30` derived from the unique ID, `10.<200 + uid[6] % 50>.<uid[7]>.1` for the device and `.2` for the host. A fixed address stays available as a build option for the first bring-up of a new port. The shared alias `probe.usb` becomes `<app>.usb`; with two devices of the same app attached, only the `<app>-<4 hex>` names are unambiguous.

### 7.4 Android hosts (found in phase 1, fix in phase 2)

Observed on a current Android phone (phase 1 image, both boards): the status LED stays orange (USB configured, no DHCP lease) and the page is unreachable. The flight recorder of those sessions shows the phone's NCM driver binding normally (`GetNtbParameters`, data alt 1 selected, profile P0 accepted), but no `SetEthernetPacketFilter` and no DHCP request. So the kernel driver attached and Android never brought the interface up.

Two causes, both confirmed (kernel and Android sources, then the experiments below):

1. **Interface name.** The host-side MAC is locally administered (first octet `02`). Linux's usbnet names a point-to-point adapter with such a MAC `usb0`, otherwise `eth0`, and Android's Ethernet service only manages interfaces matching its `eth…` pattern. Experiment: a host-side MAC with the locally-administered bit clear. Such a MAC sits in OUI space the project does not own; the owner accepted that (2026-12-05), provided the experiment shows it is what Android needs.
2. **No default route.** Android may treat an IPv4 network without a default route as not provisioned. The device never offers a router, to keep Windows and VPN routing untouched (§6). Experiment: offer DHCP option 3 only to clients whose vendor class (option 60) starts with `android-dhcp`. Windows and Linux clients get the same offer as today.

**Result of the experiments (owner's phone, Android 17 by its DHCP vendor class, RP2040, 2026-12-05):**

| Image | Host MAC | Router option | Result |
|---|---|---|---|
| phase 1 | `02:…` | never | driver binds, interface never brought up, no DHCP |
| A | `00:…` | never | lease taken, then no traffic at all (no DNS, no HTTP, no connectivity check) |
| B | `00:…` | only for `android-dhcp*` | lease taken, Android runs its connectivity checks over the link. With Wi-Fi and mobile data **off** the page loads and download, upload and CSRF self-test pass. With them on, the page does not load |

Decisions from this:
- Both changes become the default: host-side MAC with the locally-administered bit clear, and DHCP option 3 only for clients whose vendor class starts with `android-dhcp`.
- **Documented limitation:** on Android the page is reachable only while Wi-Fi and mobile data are off. Android sends app traffic over its default network, and a link without internet never becomes the default while another network works. The firmware will not fake Android's connectivity check to change that: it would take the phone's internet away and misrepresent the link.
- **The limitation applies to browsers, not to a dedicated app.** An Android app can ask the system for the Ethernet network explicitly (`ConnectivityManager.requestNetwork` with the Ethernet transport) and bind its connections to it, so it reaches the device while Wi-Fi and mobile data stay on. To be verified when such an app is written. The owner accepted the browser limitation (2026-12-05).
- With the router option the phone sends its connectivity-check lookups to the device (`connectivitycheck.gstatic.com`, `www.google.com`, also with the `.usb` suffix). They get REFUSED like every foreign name, and the device forwards nothing.

### 7.3 License

**Project license: Apache-2.0.** Every file we write starts with `SPDX-License-Identifier: Apache-2.0`. Third-party files keep their original license header (MIT, BSD-3).

Why Apache-2.0 and not GPL: all current and planned dependencies are permissive and combine cleanly with it. That includes ESP-IDF, which is itself Apache-2.0 and is incompatible with GPL-2.0-only. It is also attractive to users who want to embed an app in their own products, and it has an explicit patent grant, which MIT lacks.

Consequence: **GPL code cannot be part of default builds.** `can2040` (GPL-3.0) is therefore not used. CAN on rp2 goes through an external controller (MCP2515/MCP251xFD), and CAN-native MCUs (STM32G4/F4) are the main CAN targets. If a GPL component is ever wanted, it must be an opt-in build flag that marks the resulting binary as GPL. It is never on by default and never in CI release artifacts.

---

## 8. Phases

Each phase ends with explicit acceptance checks. Nothing moves on until the previous phase's checks pass on real hardware.

### Phase 0: repository bootstrap (small)
- Layout skeleton, submodules (pico-sdk, TinyUSB, lwIP), `.gitignore`, `README.md`, Apache-2.0 SPDX headers, `NOTICE` file (attribution for TinyUSB/lwIP/pico-sdk), `docs/`.
- GitHub Actions: build matrix (initially `probe` × `rp2040-zero`, `rp2350-nologo-usb`), artifacts uploaded. Native unit-test job (`tools/unittest`).
- **Accept:** clean clone + `git submodule update --init` + `make all` builds on a fresh Linux machine and in CI.

### Phase 1: migrate the prototype, behaviour unchanged
- Move the prototype code into `core/`, `ports/rp2/`, `boards/`, `apps/probe/` with **no functional changes** (same USB descriptors, NTB profiles, DNS/DHCP, page, fixed IP). Only the NCM variant is migrated.
- Native unit tests for the pure-logic parts, which are also the attack surface: DNS query parser, HTTP header lookup, Host/Origin/token verdict, NTB validation.
- Replace ad-hoc curl checks with `tools/hosttest/` (Python, host side). It checks DHCP lease, own DNS answers + REFUSED, mDNS, page load, `/api/info`, CSRF matrix, download CRC + throughput, upload throughput, reflash through software BOOTSEL.
- **Accept:** hosttest and unit tests pass on RP2040 and RP2350 on Linux. Throughput is not more than 10% below the prototype, both measured the same way: median of 5 runs, same host, same port, 2 MB transfers. The Windows T1–T11 checklist passes on the managed work PC (user test).

### Phase 2: HTTP server, app API, RAM diet, first real app (`wsled`)
- **First:** the HTTP server spike and decision (§5.4). The app API is written against the chosen server.
- Introduce `usbnic_app_t`, the action list and data-source interface (§5.1), the HTTP route registration with streamed POST, the shared UI shell (`core/ui`) and per-app pages. Turn `probe` into a regular app.
- Apply the Host allow-list to GETs (§6).
- Finish the port boundary: phase 1 left pico-sdk calls in core (`main.c`, `net_services`, `logring`, `blackbox`, `usbtrace`, `ncm_device`; listed in architecture.md). They move behind `port.h`.
- RAM diet to the budget in §3, with throughput re-measured after each cut. Link-time budget check enabled.
- Final USB IDs and strings (§7.1), UID-derived addressing and `<app>.usb` alias (§7.2), per-app product string and hostname prefix.
- `make flash` reads the board from `/api/info` (§5.3).
- **Android host support (§7.4).** First an experiment image on the owner's phone, then the change goes into the final descriptor set before the Windows retest.
- New `apps/wsled`: set colour/brightness/pattern of a WS2812 strip from the page (token-protected POST), status in `/api/info`. Its functions are registered as actions, as the first user of the action list.
- **Accept:** `probe` hosttest passes (updated for the new names and addresses), including a rebinding test: GET with a foreign `Host` is rejected. A `wsled` hosttest passes. Both apps build for both rp2 boards from one tree. Core `.bss` ≤ budget. Two devices attached to one Linux PC both work. Android: the owner's phone gets a lease and loads the page, or the reason it cannot is documented with recorder evidence. **The Windows T1–T11 checklist passes again on the managed work PC**, because the USB IDs, strings and addressing changed.

### Phase 2b: `tapster` app (rp2), scheduled right after phase 2
Owner request (2026-12-05). The owner's separate `tapster` project drives a modified auto-clicker tip to put precisely timed touches on a real touchscreen; today it is a vendor-HID dongle driven by a host tool. The usbnic app adds a web UI and HTTP API for the same hardware, so a managed PC or a phone can trigger touches with no driver or tool installed. It needs only the action list, not the streaming channel.

- **Functions, all registered as actions:**
  - `tapster.arm`: bring the tip to its playing state (the clicker's ON, then PLAY buttons), verified on the tip's readback line. The job fails with a clear message when the readback never toggles.
  - `tapster.tap`: one touch pulse, parameter `width_ms`.
  - `tapster.repeat`: a pulse train, parameters `width_ms`, `period_ms`, `count` (0 = until cancelled). Cancel releases the tip at once.
  - `tapster.disarm`: switch the tip off.
  - Page: width and period inputs, tap and start/stop buttons, tip state (off / armed / pulsing, readback alive), pulses done, and the last pulse's measured width.
- **Timing:** edges are fired from a hardware one-shot timer interrupt with the handler in RAM, never from the main loop (§5.5). The start request only schedules; the device times the pulse. The app calls `usbnic_set_busy(true)` while a pulse or train is active and while arming, so no flash write lengthens a touch. Arming is timed in the app's task: its button presses are 300 ms, and the core must not hold the main loop for more than ~100 ms then.
- **Port API addition:** a one-shot timer with an interrupt callback (`port_alarm_arm/cancel`). Pins go through the port's GPIO calls, shared with `multitool` later.
- **Safety rules (from the tapster project's bench work), acceptance items each:**
  - Boot: pulse line low and both button lines released before clocks and USB start. This needs an early-init hook in the app API, called before `port_init()` work that takes time.
  - Button lines are open-drain only: pressed = driven low, released = high-impedance, never driven high (the clicker's physical buttons are still fitted).
  - Maximum press time (default 10 s, configurable down), enforced on the device.
  - Unlike other apps, a job here is cancelled and the tip released on USB link down, suspend and before a reboot into the bootloader (decision on link policy, `app.h`).
  - The clicker's buttons toggle. The app reads the readback line before and after every press and never presses blind; after a firmware-only reset the tip may still be playing.
  - The tip is a 5 V circuit; the board's pins are not 5 V tolerant. The wiring (level shifter or the planned carrier board) is documented with the pin map: pulse GP0, ON GP5, PLAY GP10, readback GP29, probe output GP15 on the RP2040-Zero.
  - Limits shown on the page: taps under about 20-26 ms are missed by some panels; 80-100 ms between taps.
- **Latency measurement** stays with the host tool over HID, which has clock sync at tens of microseconds; the page does not offer it (a network link gives 0.1-1 ms). Sequences and edge capture are not in the HID firmware yet and are not added here.
- **Decided by the owner (2026-12-05):**
  1. *Source and licence.* The tapster firmware code (portable core, protocol header, board pin map) is the owner's own and is brought into this repository under Apache-2.0, reshaped to the usbnic design: the core's hardware layer maps onto `port.h`, its transport calls onto the app's HID function. The host tools stay in the tapster repository under their own licence.
  2. *HID stays.* The image is a composite device: the network function plus tapster's vendor HID interface, so the existing host tool keeps working. This is a second USB layout with its own product ID (test ID `0xCAFE:4002` until pid.codes); the host tool and its udev rule learn the new ID in the tapster repository.
- **Steps, each one flashed and checked before the next, so the host tool never breaks:**
  1. *Core: apps may add USB functions.* An app declares extra interfaces, endpoints, strings and its class callbacks; the core builds the configuration descriptor, the MS OS 2.0 set (the `WINNCM` function subset stays on the network function) and picks the PID from the layout. `probe` and its descriptors stay byte-identical. Unit test for the descriptor builder.
  2. *HID parity.* The tapster core runs inside usbnic behind the HID interface only, no page functions yet. The tapster project's own host tool passes its commands against it (info, status, pulse, train, abort, tip init, clock sync). Clock-sync spread and pulse width are compared with the original firmware and recorded; the network stack shares the main loop, so the report-complete timestamp is taken in the USB interrupt path if the main-loop version is worse.
  3. *Web UI.* The actions and page above, on the same pulse scheduler. One owner at a time: while a web job runs, HID pulse commands answer busy, and the other way round; status is visible from both sides.
  4. *Managed-PC and phone run* of the composite device: the network function must still bind without a driver, and the HID interface must not get the device blocked.
- **Parity check for step 2 and again for step 3** (from the tapster project; original firmware 0.2.0 on the same host, port, cables and panel, nothing else on that USB hub):
  - Protocol: `info` shows the same features and report size; `status`, `init` (also when already armed: the tip must not toggle off), `time`.
  - Pulse timing: 10 pulses of 50 ms every 1000 ms measure 50.003-50.004 ms, rises 1000.000 ms apart. Also 50 x 20 ms every 100 ms, and an endless train stopped by `abort`.
  - Clock sync: 20 syncs in a row all succeed; spread of the best 10 % of samples 10-30 µs; repeat syncs agree within ±40 µs; drift +23 to +33 ppm.
  - End to end on a panel: 500 of 500 taps matched, median within 0.5 ms of the original firmware's.
  - Under usbnic load (page in use, a recorder write): widths unchanged, sync spread within twice the baseline, no lost replies. Any pulse lengthened by a flash write is a failure of the busy rule.
  - Both directions of the busy answer between page and HID.
  - Safety: a held pulse is released after the maximum press time with a safety event; unplugging during an endless train releases the tip; the bootloader command switches an armed tip off first; no touch at power-on beyond the known level-shifter blip.
- **Accept:** the parity check passes. Hosttest for the app with a loopback wire from the pulse pin to a spare input (pulse width within 100 µs of the request, train period exact, cancel releases within 1 ms). The safety items above, each tested. The owner's bench test with a real tip on a panel: 100 of 100 taps registered at a width the panel accepts. Throughput and `probe` hosttest unchanged.

### Phase 3: streaming channel
- Minimal WebSocket server in `core/ws/` (single connection, text and binary frames, ping/pong, backpressure into the app through the return value of `usbnic_ws_send()`), plus `usbnic_tcp_service()` / `usbnic_tcp_enable()` (built with the `can` app, see `usbnic/tcp.h`) for raw TCP services, including the HTTP-prefix rejection (§6).
- Probe app gets a live log and a throughput test over WS.
- **Accept:** sustained WS streaming ≥ 400 KB/s on rp2 with no frame loss. Reconnect after page reload works. No RAM regression beyond budget. A cross-origin browser POST to a raw TCP test service is closed without any byte reaching the app.

### Phase 4: `jtag` app (rp2, PIO)
- PIO-based JTAG shifter. Xilinx Virtual Cable (XVC 1.0) server on TCP 2542. Web page for scan chain / IDCODE readout and enabling the XVC service (off after every boot). `shutdown()` tri-states the JTAG pins.
- **SVF player.** The page uploads an SVF file and the device plays it on the target, with progress, the failing line on a TDO mismatch, and a pass/fail result. No Vivado is needed on the PC that does the programming.
  - Intended workflow: do the programming once in Vivado against an *SVF target* instead of real hardware (`create_hw_target` with an SVF chain, then the usual `program_hw_devices` / `program_hw_cfgmem` steps, then `write_hw_svf`). The resulting file is the recorded, known-good sequence. Vivado's Tcl itself cannot run on the dongle; SVF is the portable form of it. Check the exact Tcl commands against the Vivado version in use.
  - The file is **streamed** through the device (streamed POST with backpressure, §5.1), never stored. So its size is not limited by the dongle's flash; SVF for a configuration-flash write can be tens of MB.
  - Parser scope: the SVF subset Vivado writes (`SIR`, `SDR`, `RUNTEST`, `STATE`, `ENDIR`/`ENDDR`, `HIR`/`HDR`/`TIR`/`TDR`, `FREQUENCY`, `TRST`). Anything else stops the run with a clear error. The parser is pure logic with native unit tests.
  - A safety check before any write: the page shows the scanned IDCODE and the first IDCODE check in the file, and refuses to start if they differ.
- The SVF player is an action that reads from a data source, so phase 7 can run it from a stored file.
- Optional: OpenOCD `remote_bitbang` service.
- **Accept:** Vivado Hardware Manager connects through XVC, detects a target FPGA, programs a bitstream (time recorded). IDCODE scan from the page matches. An SVF recorded in Vivado programs the same FPGA from the page; a deliberately wrong SVF (other device) is refused; a corrupted one stops at the right line.

### Phase 5: `multitool` app (rp2)
One image instead of separate `uart`, `i2c`, `spi` and GPIO apps, because their pages and plumbing would be nearly the same. Pins are assigned to functions from the page; the app refuses conflicting assignments.
- **UART** (first, because it is the most used and exercises raw TCP + WS): console in the page, raw TCP port for PuTTY/telnet, capture to a file. One hardware UART, more through PIO.
- **I2C**: bus scan, register read/write, EEPROM dump, device profiles as JSON register maps, live plot of a polled value.
- **SPI + flash programmer**: raw transfers; read/write/verify of 25-series SPI flash with a streamed file upload. Optional: flashrom `serprog` over TCP.
- **GPIO / PWM / ADC ("fixture")**: pin control and readings with a small REST API for scripts (`curl`), e.g. power-cycling a device under test.
- All outputs are high-impedance after boot and after `shutdown()`. Raw TCP services follow §6.
- Every function is an action (§5.1), e.g. "dump EEPROM", "write flash image", "capture UART for N seconds", "send UART script".
- **Accept:** UART loopback at 115200 and 1 Mbaud without loss through page and raw TCP; I2C scan and EEPROM round-trip against a known device; SPI flash write + verify of a full chip image; GPIO/ADC readings match a meter; a conflicting pin assignment is refused.

### Phase 6: firmware update from the web UI (rp2)
Change or update a dongle's firmware from its own page, with no bootloader drive. That matters on managed PCs, where the UF2 mass-storage drive is often blocked. The same mechanism turns a `multitool` dongle into a `jtag` or `can` dongle, since every app is a full image on the same core.
- **Flow:** the page uploads an image through the streamed, token-guarded POST (a core action, flagged as destructive and confirmed in the page). The device writes it to a spare flash area, verifies it, reboots into it, and falls back to the previous image if the new one does not confirm a good start.
- **Image header:** every image carries board name, app name, version and a checksum. The device refuses an image built for another board, and shows what it is about to install.
- **RP2350 first:** use the chip's boot ROM support for two image slots with fallback, and optionally signed images. Verify the exact mechanism against the pico-sdk documentation and on hardware before designing around it.
- **RP2040:** no ROM support. A small boot stage of our own selects or copies the image. It is the one part that cannot be updated in the field, so it stays minimal and is tested for power loss at every step.
- **Flash layout** becomes a per-port table (boot stage, image slots, flight recorder, later the job store). The slot-based storage from §5.2 is the place for it; part of it is reserved from phase 2 part 3 on.
- **Recovery:** the BOOT button and the UF2 bootloader stay as the last resort. `make flash` keeps working.
- **Accept (both chips):** update `probe` to a newer `probe` and to a different app from the page on Linux and on the managed Windows PC; an image for the wrong board is refused; a corrupted upload is refused and the old image keeps running; power cut during upload, during the switch and during first boot each leave a bootable device; an image that crashes at start falls back.

### Phase 7: handheld mode (rp2, boards with a display)
A battery-powered field tool: the PC is only needed to prepare jobs. Target boards: LilyGo T-Display RP2040 and Waveshare RP2350-GEEK, with or without the carrier board (§3).
- **Standalone detection:** no USB host enumerates within a few seconds of power-up, so the firmware enters handheld mode. If a host appears later it switches to normal USB-network operation.
- **Jobs:** on the PC, the page saves named jobs: an action (§5.1), its parameters and, if needed, its data file. Examples: "Flash board A" (SVF), "Read EEPROM", "Capture UART 60 s", "Send UART setup script".
- **Job store:** a small key/value store plus files. On the SD card where the board has one (FAT, so cards can also be prepared on a PC; the library must be permissively licensed), otherwise in spare flash, which limits data files to roughly 1–3 MB. This is the settings store deferred earlier.
- Firmware update (phase 6) also works from a stored file, so field devices can be updated without a PC.
- **Menu (`core/hmi`):** job list on the display; up/down/enter with two or more buttons, short press = next and long press = run with one button. Progress, pass/fail and the failing step come from the action's progress calls. Text is drawn directly, without a full frame buffer, so it fits RP2040.
- **Board capabilities** `DISPLAY`, `BUTTONS`, `SDCARD`, `BATTERY`, with display and button drivers in the port. Apps do not change.
- **Results:** every run is logged with a run counter (the boards have no clock). Captures and logs are downloaded later from the page. The store only holds jobs and what the device itself produced; it is not general file storage for the PC (§10, decision 11).
- **Safety:** an action flagged `WRITES_TARGET` checks the target's identity first (IDCODE, flash ID). Such jobs need a deliberate confirm on the device (long press), and autoplay at power-up is off unless a job is explicitly armed from the page. Without the carrier board the pins are 3.3 V with no protection; the docs say so.
- **Accept:** on both candidate boards, powered from a battery with no PC: a stored SVF job programs an FPGA and shows pass; the same job on a different target is refused before any write; a UART capture job writes a file that the page later downloads intact; pulling power mid-run leaves the store readable; plugging into a PC afterwards gives the normal USB-network device.

### Phase 8: second port + lite tier
- Port to the **STM32F411 Black Pill** (128 KB RAM; the F401 is out, see §3). It depends on the phase 2 RAM diet. Port-defined flight-recorder slots, `dfu-util` flashing. Revise the port API from what this port shows.
- Then a **SAMD21 (XIAO)** lite feasibility spike: lwIP/NTB/page sizes for 32 KB. No lite machinery is added to the core before the spike says it fits.
- **Accept:** probe hosttest passes on the F411 Black Pill, with ≥ 40 KB RAM free for an app. SAMD21 either passes a reduced hosttest or is documented as not feasible, with numbers.

### Phase 9: `can` app
- Target boards with a real CAN controller: STM32G4 (FDCAN) or F411 Black Pill + transceiver (bxCAN). For rp2: an external MCP2515/MCP251xFD over SPI. PIO-based `can2040` is GPL-3.0 and therefore excluded (see §7).
- slcan and/or cannelloni over TCP so SocketCAN tools work. Live bus view in the page via WS.
- Reception follows §5.5: controller FIFO + interrupt + ring buffer, `usbnic_set_busy(true)` while the bus is open, `shutdown()` leaves the bus. The slcan parser closes the connection on the first malformed command (§6).
- **Accept:** frames round-trip against a reference CAN adapter at 500 kbit/s and 1 Mbit/s without loss at a defined bus load, including while the page is loaded and a download runs.

### Phase 9b: `can` as a standard USB-to-CAN adapter (serial slcan), scheduled later
Owner decision (2026-12-08): planned, not started; taken up after the open items of phases 3 and 9.
- The `can` app adds a USB serial interface (CDC ACM) next to the network one, a composite device like `tapster`. The existing slcan command set runs on it, so tools that expect a serial slcan / LAWICEL adapter work without the TCP port: `slcand` directly on the tty, python-can's serial `slcan`, and Windows tools with slcan support. Windows 10/11 bind their in-box serial driver.
- The ownership rule gets a third party: one slcan client at a time, serial or TCP; the page's rules against "slcan" stay as they are. Serial input uses the same backpressure (no frame dropped while the TX queue is full), and received frames are never held back by a serial port nobody reads.
- The serial interface changes what the host sees on USB, so the Windows checklist is run again on the home and the managed PC (§9).
- Not planned here: a `gs_usb` (candleLight-compatible) interface. It would give SocketCAN on Linux without `slcand`, but the Linux driver binds to a fixed list of USB IDs. Reconsider only if that is wanted.
- **Accept:** the phase 9 round trips at 500 kbit/s and 1 Mbit/s through the serial port on Linux (`slcand`) and with python-can on Windows; the network side (page, slcan over TCP, live view, firmware update) unchanged in hosttest; the device enumerates on the managed PC without prompts or admin rights.

### Phase 9c: CAN event logger (rule-based, stand-alone), scheduled later
Owner decision (2026-12-08): planned as a later phase, not started. Purpose: catch rare events on a bus unattended and keep the traffic around them, for weeks or months, without storing every frame. Whether it earns its place is decided after step 1.
- **Mode.** Powered with no USB host (a power bank, or the vehicle supply through a switched 12 V adapter): the board opens the bus listen-only and logs by its rules. Attached to a PC it is the adapter of phase 9, and the page lists and downloads what was logged. It never transmits in logger mode.
- **What is stored.** Not the traffic, only events:
  - a rule fired: the frame or the value;
  - a snapshot: the last seconds of all traffic are kept in RAM, and a rule can save that window plus some seconds after it;
  - summaries: per period, minimum, maximum and mean of chosen signals, and frame counts;
  - bus health without any rule: error-state changes, bus-off, a silent bus.
- **Rules.** A short text list, edited in the page, stored on the device. Each rule has four parts:
  - match: identifier and mask, standard or extended, optionally a signal in the data (start bit, length, byte order, scale, offset);
  - condition: changed, equal, above or below a value, the message missing for N ms, a rate outside a range;
  - action: log the frame, log the value, save a snapshot, count;
  - limit: at most once per N seconds, so that one chattering signal cannot fill the memory.
- **Storage.** The on-board flash, append-only records with a checksum, like the flight recorder: power may be cut at any moment and at most the last moments are lost. A size limit per kind of record; when full, the oldest summaries go first, snapshots are kept. A microSD card is not part of this phase.
- **Time.** No clock on the board: records carry the time since power-on and a session number; the page can set the wall-clock time while attached, valid until power is lost.
- **Hardware (step 2 only).** A switched 12 V supply for the OBD2 port: an automotive-rated converter with reverse-polarity and transient protection. The switch is the owner's answer to battery drain, so no sleep or wake-on-bus is needed. The board's termination stays off on a vehicle bus.
- **Steps.** 1: rules, snapshots, summaries and the download page on the existing board, powered from USB, tried on a bench bus and in a vehicle with the bit rate found by listening. 2: the 12 V adapter. Step 2 only if step 1 showed something worth having.
- **Known limits.** On a vehicle the meaning of the frames is proprietary; rules can only use what the user knows about the bus. Many newer vehicles show no traffic on the OBD2 port until a tester asks; reading the standard OBD-II values would mean transmitting, which is not planned here. Classic CAN only.
- **Accept (step 1):** rules are unit-tested as pure logic; a rule set on the bench against the reference adapter logs exactly the expected events at full bus load with no receive overflow; a snapshot contains the frames before and after its trigger in order; power cut during logging loses no earlier record; the adapter mode of phase 9 is unchanged in hosttest.

### Later / optional
Android companion app for field debugging and flashing (uses the same HTTP API and action list as the page, bound to the Ethernet network, see §7.4; it needs the API to be stable and documented, cleartext HTTP allowed for the device address, and the token from `GET /api/session`); settings store + user-set hostnames; persisted "service enabled" state; macOS test; signed images on RP2350; logic analyzer / passive bus sniffer; Modbus TCP-to-RTU gateway; SWD probe (must not use GPL code).


---

## 9. Testing and quality

- **Host regression test** (`tools/hosttest`): run after every flash. It's the acceptance gate for phases 1–9.
- **Native unit tests** (`tools/unittest`): the parsers and the security verdict, compiled for the host and run in CI on every push.
- **CI**: every push builds the full app × board matrix. Warnings are errors for core.
- **Windows checklist** (`docs/windows-checklist.md`): T1–T11 steps + the read-only `win-diag.ps1`, run by a human on the managed PC per release, and after any change the host can see on USB (IDs, strings, descriptors, NTB profiles).
- **Memory budgets** per board (§3), checked at link time (`size` thresholds in CMake), so RAM growth is noticed when it happens.
- **Versioning**: semantic version tags, version + git hash in `/api/info` and the USB serial/BCD.
- **Release artifacts**: CI attaches UF2/BIN per app × board to GitHub releases.

---

## 10. Decisions

| # | Topic | Decision (owner, 2026-12-05) |
|---|---|---|
| 1 | License | Apache-2.0 (§7.3). The repo's initial `LICENSE` (GPL-2.0) is replaced in the first commit |
| 2 | USB IDs | pid.codes; one PID for the NCM layout, app in the product string (§7.1) |
| 3 | Second port | STM32F411 Black Pill, after the RAM diet. SAMD21 is a spike afterwards |
| 4 | RNDIS | dropped from the build matrix; not migrated (§2) |
| 5 | Prototype history | start clean with the migrated layout. Test logs from the managed PC contain internal hostnames and **are never committed**; only the sanitised results tables go in |
| 6 | Spec document | **not committed.** The prototype phase turned the spec into this generic plan, and leaving the original out keeps company-specific content off the public repo |
| 7 | Hostnames | `<app>-<4 hex of UID>.local` / `.usb`. User-set names wait for a settings store (later) |
| 8 | Raw services | off after every boot, enabled from the page, state not persisted (§6) |
| 9 | Addressing | UID-derived `/30` by default (§7.2) |
| 11 | Apps | `uart`/`i2c`/`spi`/GPIO are one `multitool` app (phase 5, after `jtag`); the `jtag` app gets an SVF player (phase 4). Not to be built: browser-reachable file storage, keyboard/mouse emulation, Wi-Fi/Ethernet bridging, since they defeat endpoint policy on managed PCs |
| 14 | Firmware update from the page | phase 6, after `multitool`. RP2350 first (boot ROM image slots), then RP2040 with a small boot stage |
| 12 | Handheld mode | phase 7, after `multitool`. Candidates: LilyGo T-Display RP2040, Waveshare RP2350-GEEK, optionally on an owner-designed carrier board. All app functions are registered as actions from phase 2 on, so the menu needs no app changes |
| 13 | Android hosts | best-effort support, fixed in phase 2 (§7.4) |
| 15 | `tapster` app | web UI for one-shot and repeated touch pulses on the owner's auto-clicker tip, phase 2b. Composite device: network plus the existing vendor HID interface, own PID. The tapster firmware code moves here under Apache-2.0; built in steps so the host tool keeps working (§8) |
| 16 | USB strings | manufacturer `usbnic`, product `usbnic <app>`, interface `usbnic network`; VID/PID stays `0xCAFE:4001` through phase 2 |
| 10 | Tiers | full tier only; lite is a spike. Blue Pill and ESP32 are out (§2, §3) |

Still open: HTTP server option A or B (§5.4), which the spike at the start of phase 2 closes.

---

## 11. Risks

| Risk | Impact | Mitigation |
|---|---|---|
| Windows NCM driver changes behaviour in a future update | devices stop working on managed PCs | keep the NTB profile auto-fallback, flight recorder and `win-diag.ps1`; the RNDIS variant still exists in the prototype tree |
| Handheld boards differ from their descriptions (pins, buttons, SD wiring) | phase 7 board files wrong | check each real board before writing its board file; carrier board as fallback |
| Power bank switches off at low load | handheld run loses power | prefer boards with a battery connector; store must survive power loss |
| Android fix (host MAC, conditional router option) disturbs Windows | managed-PC regression | experiment image first; the final choice is part of the phase 2 Windows retest; router option only for Android's DHCP vendor class |
| Firmware update bricks a device | field device unusable until someone presses BOOT | fallback to the previous image, power-loss tests in acceptance, UF2 bootloader always available |
| Port abstraction designed around rp2 only | painful second port | budget phase 8 for API revision; keep port API small |
| Lite boards can't fit NCM + lwIP | lite tier unusable | phase 8 spike with numbers before committing to lite apps |
| RAM diet costs throughput | 128 KB STM32 parts can't be full tier | cut one buffer at a time in phase 2 and re-measure; rp2 keeps larger values per board |
| Own HTTP server has parser bugs | security or stability regressions | native unit tests + fuzzing of the parser in CI; hosttest CSRF and rebinding matrix |
| Core latency (5 ms TX spin, flash writes) disturbs real-time apps | lost CAN frames, JTAG stalls | timing model in §5.5: interrupt + ring buffer, no flash writes while busy; phase 9 acceptance runs under network load |
| pid.codes PID not granted in time | phase 2 retest uses provisional IDs | apply during phase 1; if late, retest again when the final ID lands |
| Full-speed USB caps throughput at ~0.5–0.7 MB/s | JTAG/streaming slower than dedicated probes | measure per app. For JTAG, bitstream programming time is the acceptance metric |
| Patched TinyUSB file drifts from upstream | merge pain on TinyUSB updates | upstream fixes; keep patch minimal and marked |
| Corporate EDR/VPN policies differ per company | go/no-go varies | Windows checklist per release; results tables in docs |

---

## 12. Change log

**Revision 2 (2026-12-05)**, after review against the prototype source and build output. All points were accepted by the owner.

- §5.4 new: HTTP server decision. Stock lwIP `httpd` can't check `Host` on GET, upgrade to WebSocket, or stream routed POST bodies.
- §3: RAM budget from the measured 114 KB `.bss`; F401 and Blue Pill removed; lite tier reduced to a spike.
- §6: raw TCP services reject HTTP-looking connections (a browser could otherwise inject slcan commands); they are off after every boot, not persisted.
- §5.5 new: timing and concurrency model (5 ms TX spin, 100–250 ms flash writes, busy flag, core 1).
- §5.1: backpressure return values, streamed POST, `shutdown()` hook, defined network states. No settings store for now.
- §5.2: flight-recorder storage is port-defined.
- §7.1, §7.2 new: USB IDs (pid.codes, one PID) and UID-derived addressing.
- §2: ESP32, RNDIS and Blue Pill moved to non-goals; macOS marked untested; reproducible version stamp.
- §8: phase 2 gains the HTTP spike, RAM diet, final IDs and a second managed-PC run; unit tests from phase 1; throughput criterion defined.
- §1: lessons 7–9 added; lesson 4 reworded.
- §10: open questions replaced by the decisions table.
- §10 #6 closed afterwards: the original spec document is not committed.

**Revision 3 (2026-12-05)**, owner decisions.

- §8: SVF player added to phase 4 (`jtag`). New phase 5 `multitool` (UART, I2C, SPI + flash programmer, GPIO/PWM/ADC). Second port moved to phase 6, `can` to phase 7; all phase references renumbered.
- §8 Later: standalone player recorded as a candidate, not scheduled.
- §10: decision 11 (apps).

**Revision 4 (2026-12-05)**, owner decisions.

- §5.1: action list and data-source interface; every app function is an action, used by the page, scripts and the handheld menu. Introduced in phase 2.
- §8: new phase 6 handheld mode (replaces the "standalone player" candidate). Second port is now phase 7, `can` phase 8.
- §3: handheld candidate boards, carrier board, capabilities `DISPLAY`, `BUTTONS`, `SDCARD`, `BATTERY`.
- §10: decision 12. §11: two handheld risks.

**Revision 5 (2026-12-05)**

- Phase 1 closed: Linux acceptance on RP2040 and RP2350, and the owner's Windows runs on the home PC and the managed PC with both boards (download, upload, CSRF self-test pass).
- §7.4 new: Android hosts do not bring the interface up; two experiments and the fix are part of phase 2. §10 decision 13, §11 risk.

**Revision 6 (2026-12-05)**, owner decision.

- §8: new phase 6, firmware update from the web UI. Handheld mode is now phase 7, second port phase 8, `can` phase 9. §10 decision 14, §11 risk.

**Revision 7 (2026-12-05)**, owner request and decisions.

- §8: new phase 2b, the `tapster` app (touch pulses from the web UI), with the safety rules taken from the tapster project. §10 decision 15: composite device with HID, code brought in under Apache-2.0, four steps.
- §10 decision 16: USB strings accepted; the test VID/PID stays through phase 2.
- §3: measured RAM after the diet recorded (76 KB static, 20 KB lwIP heap); the phase 8 acceptance is ≥ 40 KB free for an app.

**Revision 8 (2026-12-05)**

- Phase 2 closed. Linux acceptance on both chips, two devices at once behind one hub. The owner's runs of the final image (renamed device, per-device `/30`, MS OS 2.0 set without the GUID property) on the home PC, the managed PC and an Android phone, with both boards: page, download, upload and CSRF self-test pass. On Windows the first plug of each device takes about 30 s until the lease (one-time device setup); every replug is immediate. On the phone the page opens with Wi-Fi and mobile data off, as before (§7.4).
- Phase 2b in progress: step 1 (apps may add USB functions) is in; step 2 (HID parity) is being tested. `wsled` is frozen at its first version at the owner's request; it has not driven a real strip.

**Revision 9 (2026-12-05)**

- Phase 2b closed. The `tapster` app is a composite device (network plus the vendor HID interface) and passes on the owner's bench with a real tip: the host tool's parity list against the original firmware (pulse widths, clock sync, panel latency 100 of 100), the web actions (arm, tap, repeat, disarm; 100 of 100 touches), release on link loss, tips off before the bootloader. It works on the home and the managed Windows PC. Results are in `docs/tapster-notes.md`.
- Added during the phase, by owner decision: an opt-in HID host keep-alive (protocol 0.2, also in the tapster project's own firmware and host tool), a max press limit for held ON/PLAY lines, a time limit for endless web trains, and web taps refused on an unarmed tip.
- Core changes that came out of it: apps may add USB functions; `bcdDevice` and bus power are fixed per layout; parameters that do not fit are rejected; the flight recorder writes in steps (longest main-loop pass on the bench 156 ms to 38 ms); the host test always releases what it started.
- Next by the plan: phase 3, the streaming channel.

**Revision 10 (2026-12-05)**, owner decision on the order.

- The web UI was redesigned after phase 2b: `/` is the app's page, `/system` the core's page for every app (version, log, recorder, self-test, bootloader, and the place for firmware update).
- **Next: firmware update from the web UI** (the work described as phase 6), before the streaming channel. Design first, then RP2350, then RP2040; the acceptance list of phase 6 stands.
- **After it: the `can` app** (the work described as phase 9), first on the Waveshare RP2350-CAN board, which the owner has for testing. The board's CAN controller sits on SPI, which matches the phase 9 rule for rp2 (an external controller, no PIO CAN). The parts of the streaming channel that `can` needs (a raw TCP service for slcan, a live view) are built with it.
- Phases 3 to 5, 7 and 8 keep their content and follow afterwards; their numbers are no longer the order.

**Revision 11 (2026-12-06)**, firmware update built.

- Firmware update from the System page works on both chips: RP2350 with the boot ROM's A/B partitions, RP2040 with a small boot stage and images linked for both slots. Details and the table of what was verified on hardware are in `architecture.md`.
- Tested on Linux: updates in both directions and across apps, refusals, revert after 120 s without a host, fault injection at each step, and 327 scripted power cuts on the two chips with no board left unbootable.
- Open for acceptance: the run on Windows (home and managed PC), and touches on the bench panel after the tapster dongle's update.
- Known limits, accepted: RP2040 does not checksum a bought image at boot; on RP2350 a power cut during the ROM's buy loses the new image (the previous one keeps running).
- Next: the `can` app on the Waveshare RP2350-CAN board (MCP2515-compatible controller on SPI, classic CAN), with our own driver.

**Revision 12 (2026-12-07)**, `can` app built and tested on hardware.

- The `can` app runs on the Waveshare RP2350-CAN board with our own driver for its MCP2515-compatible controller (classic CAN, no GPL code). slcan over a raw TCP service (port 3333), so python-can and SocketCAN (`slcand` through a pty) work; the page shows bus state and counters. Details and the result tables are in `architecture.md`.
- Tested on Linux against a second node (a USB CAN adapter): 125 kbit/s to 1 Mbit/s in both directions, 60 s at 1 Mbit/s without loss, internal loopback at every rate. The phase 9 acceptance at 500 kbit/s and 1 Mbit/s is met on Linux.
- Board finding: the board's regulator must be held in PWM mode (GPIO23 high, first thing in `main()`); in power-save mode the 3.3 V rail dropped while the firmware idled.
- Core fixes that came out of the CAN tests: held TCP input is bounded for raw TCP services and HTTP (a full receive pool had stopped the device), a rescue for a starved receive pool, raw TCP sends staged and flushed once per loop pass.
- Since revision 11, also: a soft hold-off of flight-recorder writes while an app wants quiet (tapster HID clients); the request path of the HTTP server without printf; the whole main loop profiled (`loop_part_max`, 11 steps); busy/idle log lines rate-limited.
- Known limits, accepted: internal loopback at 1 Mbit/s and full rate may lose a frame; a client that sends thousands of frames at 1 Mbit/s before reading loses some; a HID client sending one report or more per second keeps the flight recorder from writing.
- Open for acceptance: the Windows runs (firmware update on the home and the managed PC; python-can against the CAN board); the live bus view in the page waits for the streaming channel.
- Next by the plan: phase 3, the streaming channel.

**Revision 13 (2026-12-08)**, streaming channel in the core; Windows runs done.

- The owner tested the `probe` dongle and the CAN board on the home PC and the managed PC: working. The open acceptance items of revisions 11 and 12 on Windows are closed.
- Phase 3, the streaming channel, is in the core: one WebSocket (`/api/ws`) with channels inside it, the handshake guarded like the HTTP API (Host, exact Origin, token as a subprotocol, never in the URL), the newest connection takes over. Own SHA-1, base64 and frame parser, unit-tested. Details are in `architecture.md`.
- First users: the device log live on the `probe` page, and a stream test (`probe.stream`). A shared page script (`/usbnic-ws.js`) reconnects and detects a dead stream.
- Measured on RP2350: 825 KB/s device to PC (2 MB, median), 790–802 KB/s into a Chromium page; hosttest passes with a stdlib WebSocket client and a headless-browser check of the page.
- Open: the same run on RP2040 (acceptance ≥ 400 KB/s, and the RAM budget, which is tight there); Firefox and Safari are untested; the stream on Windows (add to the checklist for the next owner run).
- The live CAN bus view is built and tested on Linux: transmit confirmation from the controller, bus ownership between page and slcan (slcan wins), a binary frame channel, and the page (one row per ID, a trace of the last 5000 frames, pause, filter, losses always shown). At 1 Mbit/s full rate (8227 frames/s) the page showed every frame for 3 minutes. Open: the owner's look at the page.
- Later item: HTTP output fairness against slcan. A heavy HTTP download at full bus rate can overflow the receive ring (also before the live view); limit HTTP output while CAN frames back up.
- Added to the plan (owner decision): phase 9b, a USB serial slcan interface so the CAN board also works as a standard USB-to-CAN adapter. Not started.
- Added to the plan (owner decision): phase 9c, a rule-based CAN event logger for stand-alone use (events, snapshots and summaries, not all traffic). Not started.
