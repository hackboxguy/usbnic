# usbnic architecture

This describes the tree during phase 2. Phase 1 moved the prototype into the core / port / app layout; phase 2 added the own HTTP server, the app API (`core/include/usbnic/app.h`), the port API (`core/include/usbnic/port.h`), the RAM diet and the final names and addressing.

## Layers

```
apps/probe/        probe.c (usbnic_app: test routes, actions), www/ page, app identity (app_config.h)
apps/wsled/        wsled.c (WS2812 LEDs: actions wsled.set / wsled.off), www/ page
apps/tapster/      tapster.c (HID function, port glue), tapster_core.c (from the tapster project), www/ page
core/              USB-NCM device, network services, diagnostics, main loop
  include/usbnic/  public headers: app.h (app, actions, data source), http.h, json.h, port.h, usb.h
  app/             core routes (/api/session, info, log, bbN, bootsel, csrf-check), actions + jobs, app glue
  ui/              the core's web files: page shell (usbnic.js), shared styles and components
                   (usbnic.css), the system page (system.html, system.js), favicon.svg
  usb/             descriptors + MS OS 2.0, patched NCM driver, NTB check, tusb_config.h
  net/             netif glue, DHCP/DNS/mDNS setup, own-name DNS, lwipopts.h
  http/            HTTP server, request parser, token/Host/Origin guard, JSON writer
  diag/            log ring, stats, USB trace, flight recorder
ports/rp2/         port.c (port API on pico-sdk, flash layout), WS2812 LED (PIO), flashing (flash.sh)
boards/<board>/    board.cmake (port, chip, RAM/flash, capabilities), board.h
third_party/       pico-sdk, TinyUSB, lwIP (pinned submodules)
```

One build is one app for one board. `CMakeLists.txt` loads the board and app descriptions, rejects combinations whose requirements don't match, then lets the port set up its SDK and calls, in order, `usbnic_port_configure`, `usbnic_core_configure` and `usbnic_app_configure` on the single `usbnic` executable target.

**Header lookup.** Core files include `usbnic_config.h`, which includes the app's `app_config.h` and declares the device identity (`g_ids`) derived from the chip's unique ID. `usbnic_config.h` derives the host-visible names from the app name; an app overrides a `USBNIC_` name in `app_config.h` only if it must. Board specifics (`USBNIC_LED_*`) come from `boards/<board>/board.h`.

**Port API** (`core/include/usbnic/port.h`, rp2: `ports/rp2/port.c`). The core and apps reach the chip only through it (and TinyUSB/lwIP): time, unique ID, random numbers, watchdog and reset reason, reboot to the bootloader, short critical sections, GPIO (push-pull outputs written together, open-drain lines that never drive high, inputs, the state of a pin read back), a one-shot microsecond alarm with an interrupt callback, the optional debug UART, the flash layout table and the flight-recorder slots (erase/write/read). Code on a tight interrupt path is declared `USBNIC_RAMFUNC(name)`: rp2 keeps it in RAM (`ports/rp2/usbnic_port_defs.h`), as are the alarm, pin-write, time and interrupt-mask calls. The second port (STM32, phase 8) will show where the boundary needs to move.

**Flash layout.** Each port describes its flash as a fixed table (`port_flash_layout()`), so later features have their place from the start and the flight recorder never moves. rp2:

| Region | 2 MB flash (RP2040-Zero) | 4 MB flash (RP2350 stick) | Use |
|---|---|---|---|
| image | 0 – 960 KB | 0 – 1984 KB | the running firmware (checked at link time) |
| image2 | 960 – 1920 KB | 1984 – 3968 KB | second image slot (phase 6: firmware update from the web UI) |
| jobstore | 64 KB before the recorder | same | stored files / jobs (phase 7) |
| recorder | last 64 KB (4 × 16 KB) | same | flight recorder, where phase 1 put it |

**Identity in the image.** Every image carries `usbnic-id:app=…;board=…;chip=…;version=…;date=…;api=…` as a plain string (`strings file.bin | grep usbnic-id:`; it is also the first log line of every boot). On rp2 the same is in picotool binary info (`picotool info -a file.uf2`: program name `usbnic-<app>`, version, build date, build attributes `app=`, `board=`, `chip=`). The pico-sdk's own build date (`__DATE__`) is switched off, so an image depends only on the source.

**Version.** From git (`git describe --tags`, else `0.0.0-g<hash>[-dirty]`); in a source archive without git metadata from `VERSION`, which `git archive` and GitHub's source downloads fill in (`export-subst`), or from `-DUSBNIC_VERSION_OVERRIDE=` / `make USBNIC_VERSION=`. The version is not in the USB descriptors (see USB).

## Main loop

Bare metal, `NO_SYS=1`, single core (core 1 is reserved for apps, plan §5.5). Each pass:

| Step | What |
|---|---|
| `tud_task()` | TinyUSB device stack: control requests, NCM transfers, the app's USB function callbacks |
| `usbtrace_task()` | log USB events captured in the ISR (SETUP, reset, stall) |
| `net_glue_poll()` | received frames into lwIP; queued TX frames out |
| `ncm_profile_task()` | NTB profile fallback timer |
| `sys_check_timeouts()` | lwIP timers (TCP, DHCP server, mDNS) |
| `net_services_task()` | lease watch, DHCP/DNS logging |
| `led_task()` | status LED |
| `blackbox_task()` | flight-recorder snapshots, spread over passes: one 4 KB sector erase (15–90 ms, interrupts off) or up to 10 ms of page writes per pass, header page last (a slot is valid only when whole); paused while the app is busy; `blackbox_snapshot_now()` before a reboot writes in one go |
| `app_glue_task()` | network state → the app's `on_net()`, the app's `task()`, resume paused uploads |

The watchdog (2 s) is fed once per pass. `/api/info` reports `loops_per_s`, the longest pass (`loop_max_us`) and the longest time per step (`loop_part_max`). `usb_evt_lat_max_us` and `usb_evt_lat_hist` (< 100 µs, < 1 ms, < 10 ms, more) measure how long a USB event waits from its interrupt to the end of the `tud_task()` that handled it (TinyUSB's `tud_event_hook_cb`): the bound on how late a timestamp taken in a class callback is.

## USB

USB identity (plan §7.1): test VID `0xCAFE` until pid.codes IDs are granted (owner decision: kept through phase 2 and its Windows retest); one PID per descriptor layout, shared by all apps with that layout, with its `bcdDevice` and bus power (`core/usb/usb_layout.c`: `ncm` `0x4001`, 100 mA; `ncm+tapster-hid` `0x4002`, 250 mA, the tip runs from the dongle's 5 V; `bcdDevice` `0x0100` for both). Manufacturer `usbnic`, product `usbnic <app>`, interface `<app> network` (Windows names the adapter "usbnic <app> network"), serial = chip UID. `bcdDevice` is per layout, not the firmware version: Windows sets a device up again (about 30 s on the first plug) when its identity data changes, so it changes only with the layout's USB functions. The version is in `/api/info`, the `usbnic-id` string, picotool info and the page header.

**Layout** (`core/usb/usb_layout.c`, unit-tested; app API `core/include/usbnic/usb.h`). The configuration descriptor is built at boot from a list of functions: the network function first (`core/usb/ncm_function.c`: interfaces 0–1, endpoints 1–2, strings 4–5), then the functions the app lists in `usbnic_app_t.usb_functions`. The core numbers their interfaces, endpoints and strings (from 6), and takes the product ID from the layout (the function names joined with `+`: `ncm` → `0x4001`, `ncm+tapster-hid` → `0x4002`). A function brings its descriptor writer and, if it is not a TinyUSB built-in class, its TinyUSB application driver; the driver list starts with the patched NCM driver. A layout without a product ID, or one that does not fit, is not enumerated half-built: the device falls back to the network function alone and logs why. `/api/info` → `usb_layout` shows the layout in use. The unit test checks that the network-only layout is byte-identical to the released descriptor.

One configuration, an IAD with CDC-NCM: notification EP 0x81 (64 B, interrupt), data EP 0x02 OUT / 0x82 IN (64 B bulk). `bcdUSB` 2.01 with a BOS descriptor whose MS OS 2.0 set gives the function the compatible ID `WINNCM`, so Windows 10 2004+ and 11 bind the in-box `UsbNcm.sys` without a driver package. The prototype's `DeviceInterfaceGUIDs` property (TinyUSB's example GUID) is gone; UsbNcm does not need it.

`core/usb/ncm_device.c` is TinyUSB 0.18.0's NCM driver with the fixes Windows needs (markers `PROBE` and `USBNIC`): it answers every NCM 1.0 class request instead of stalling, honours `SetNtbInputSize`, re-sends the "connected" notification on every `SetInterface(alt 1)`, and cycles NTB parameter profiles: if the host does not select alt 1 within 2.5 s of `GetNtbParameters`, the device re-enumerates with the next profile (P0 3020 B / divisor 4 / 6 datagrams, then P1 3200 B / divisor 4). It is registered as an application driver; the SDK's copy stays compiled out (`CFG_TUD_NCM 0`).

Received NTBs are checked by `ncm_ntb_validate()` (`core/usb/ntb_validate.c`) before any datagram is handed on. This is the host-controlled input on the USB side and is unit-tested.

## Network

- **Addressing** (plan §7.2): a `/30` derived from the chip UID, device `10.<200 + uid[6] % 50>.<uid[7]>.1`, host `.2`, so several devices can share a PC. A build with `USBNIC_FIXED_IP=1` (via `make exp`) uses the prototype's `192.168.7.1/24` for bringing up a new port. `tools/flash.sh` and `hosttest.py` find a device from the PC's own addresses (the host holds `.2` of such a `/30`).
- **Names**: hostname `<app>-<4 hex of UID>` (`.local` via mDNS, `.usb` via the own DNS), alias `<app>.usb`. With two devices of the same app attached, only the `<app>-xxxx` names are unambiguous.
- **MAC addresses**: both derived from the chip UID. The device side (lwIP) is locally administered (`02:…`). The host side (`iMACAddress`) has the locally-administered bit clear (`00:…`), so Linux names the adapter `eth*` instead of `usb*`; Android only manages `eth*` adapters on some versions and vendor images ([android-notes.md](android-notes.md)).
- **DHCP** (`dhserver.c` from TinyUSB): one lease. The router option (default route) is sent **only** when the DHCP vendor class (option 60) starts with `android-dhcp`; Windows, Linux and every other client get none, so their default route is never touched. An lwIP IPv4 input hook (`usbnic_ip4_input_hook()` in `net_services.c`) logs each request's vendor class and sets the router per request. `hosttest.py` (as root) checks the rule with simulated DISCOVERs.
- **DNS** (`dns_own.c`, parser in `dns_parse.c`): answers A for `<host>.usb`, `<host>.local` and the app alias (`<app>.usb`). Other names get **REFUSED** (never NXDOMAIN, never forwarded), so the host moves on to its real DNS and caches nothing negative.
- **mDNS** (lwIP): `<host>.local`.
- **TX path**: if both IN NTBs are busy, spin in `tud_task()` for up to 5 ms (draining queued frames first, in order), then queue (24 slots). A frame is dropped only if the queue is full or USB goes away; dropping on a timeout cost a TCP retransmission (~3 s) each time. Until phase 2 the spin ran only while the queue was empty, so a single 5 ms hiccup during a long download sent every later frame through the queue, drained only from the main loop at ~300 KB/s instead of 500 KB/s (triggered by the page polling `/api/info`). `/api/info` → `txq_spills` counts frames that had to be queued.

## HTTP and security

The core HTTP server (`core/http/http_server.c`, raw lwIP TCP API; request parser `http_parse.c`, unit-tested) serves the page and the API. Static files are embedded at build time (`usbnic_embed_files()`) and sent from flash without copying. **Every** request, GET included, must carry an allowed `Host` (the device IP, `<host>.local`, `<host>.usb`, the alias; optional `:port`); otherwise 403, which defeats DNS rebinding. Every state-changing request is a POST that must also carry the per-boot 128-bit token (header `X-Usbnic-Token`; the page reads the token and the header name from `GET /api/session`) **and**, if present, an `Origin` of `http://<allowed host>`. POST bodies are streamed with TCP window back-pressure, never buffered. Response data is copied into the lwIP heap until acknowledged; the server stops queueing while less than 4 KB of the heap would stay free (`HTTP_MEM_RESERVE`), so concurrent downloads cannot starve DHCP, DNS, mDNS or ARP replies (`/api/info` → `http_mem_waits`). Up to 5 connections; idle keep-alive connections close after ~10 s. When all 5 are in use and a new one arrives (a browser reloading a page whose polls held the slots), the server closes the idle connection that has waited longest for its next request, preferring one that has answered one, and browsers resend on it; only if none is idle is the new one refused (`/api/info` → `http_evicted`, `http_refused`). Before, the new connection was always refused, and a reload during a tapster run could lose a script. Other methods get 405. No response carries CORS headers, so a cross-origin request with the token header fails at the preflight. The verdict is `http_csrf_verdict()` in `core/http/http_guard.c` (unit-tested).

## App API

`core/include/usbnic/app.h`. One app per image: the app defines `const usbnic_app_t usbnic_app` with `name` and the callbacks `early_init` (first thing after reset, before the LED self-test and USB: pins that drive hardware into their safe state, port calls only), `init` (register routes and actions), `task` (every pass, must not block more than ~1 ms), `on_net` (`DOWN`, `USB_MOUNTED`, `LINK_UP`, `LEASED`), `shutdown` (before any reboot: leave pins and buses safe), `info_json` (fields inside `"app":{…}` of `/api/info`), `usb_functions` (USB functions after the network function, see USB) and `on_usb` (bus events for apps with a USB function: mounted, unmounted, suspended, resumed). `usbnic_request_bootloader()` reboots into the bootloader through the same path as `POST /api/bootsel` (the app's `shutdown()` first). USB identity stays compile-time in `app_config.h`.

**Handlers never block.** A GET handler, and a POST's `end(r, true)`, must set exactly one response before returning (otherwise 500). Anything longer is an **action**: registered once with an id, a title and flags (`NEEDS_SOURCE`, `WRITES_TARGET`), started by `POST /api/action/<id>` (token-guarded like every POST), answered at once (`{"ok":true,"job":N,"state":…}`), run from the app's `task()`, reporting with `usbnic_action_progress()` / `usbnic_action_done()`. One job runs at a time; a second start gets 409 with the running job's id. `GET /api/job` is cheap to poll, and the last result stays until the next job starts. `POST /api/job/cancel`, an aborted upload or the link going down call the action's `cancel()` and end the job as failed. `GET /api/actions` lists the actions and flags so a UI can ask for confirmation before `WRITES_TARGET` ones.

**Data source.** An action reads bulk data through `usbnic_source_read()` / `_size()` / `_state()` (`MORE`, `END`, `FAILED`), never from HTTP. Today the source is the body of the starting POST, streamed through a 4 KB ring: when the ring is full the TCP window stays closed, so the upload runs at the speed the action reads (probe's `probe.consume` test: ~490 KB/s at no work, paced by `work=4000` to ~245 KB/s). A stored file (phase 7) will implement the same calls.

**API version.** `/api/session` and `/api/info` carry `"api": 1` (`USBNIC_API_VERSION`) and the app name, for the page, scripts and a companion app. Jobs are cancelled when the USB link goes down, until phase 7 (handheld) revisits this; the rule lives in `jobs_on_net()` in `core/app/app_glue.c`.

**Pages.** `/` is the app's page: only the running app's controls and its own status. `/system` is the core's page, the same for every app: firmware identity, network and USB state, how the page was reached (proxy check), the log (live, download), flight-recorder downloads, the CSRF self-test, reboot to the bootloader, a placeholder for firmware update, and collapsed diagnostics (core counters, DNS lookups for other names, the actions list). Apps add nothing to it.

The core embeds its own files (`core/ui`: `usbnic.css`, `usbnic.js`, `system.html`, `system.js`, `favicon.svg`) in a table looked up before the app's (`usbnic_app_www()`: `index.html`, `app.js`), so an app cannot replace the shell or `/system`. The shell (`usbnic.start()`) loads `/api/session` and builds what every page shares: a header with the app name, the link state (leased / no lease / reconnecting), the firmware version and a gear to `/system`; a banner with Stop while a job runs; error toasts with the device's text. It polls `/api/info` and `/api/job` (`u.onInfo`, `u.onJob`), and offers components: slider with value bubble (linear or logarithmic, with a refused range and a warning zone), switch, key/value table, actions list; `u.api()` adds the token to POSTs, `u.store` keeps page settings in the browser (never on the device). Device text is only ever set as text.

The styles use CSS variables, one accent colour, light and dark by `prefers-color-scheme`, text contrast at least 4.5:1, focus rings, and 44 px touch targets. Nothing is loaded from elsewhere, and pages carry no inline script or style, so pages are served with `Content-Security-Policy: default-src 'self'` (plus `base-uri 'none'`, `form-action 'none'`); app pages get `connect-src 'self'`, only `/system` gets `connect-src *`, which its CSRF self-test needs to send a real cross-origin request. Every response keeps `frame-ancestors 'none'`.

**Through a reverse proxy** (e.g. a host that forwards the device's page to another PC, rewriting Host and Origin): the pages work, as every URL is relative and the token is a header. Two checks on `/system` mean less there. The proxy check compares the boot nonce and the address the device saw the browser at with the leased address. A proxy on the host that holds the lease passes it, so "pass" there does not mean "direct"; it catches a proxy elsewhere. In the CSRF self-test, steps 4 and 5 target the device's other name (`<app>.usb` when the page was loaded by an IP address). If that name does not resolve on the browser's PC, both end "blocked" and pass without reaching the device; run T10 on a PC attached to the device.

## Apps

- **probe**: diagnostics and the regression reference: download/upload test routes, the data-source test action, the T9/T10 page, the results JSON.
- **wsled**: WS2812 LEDs from the page or a script. Pixel 0 is the board's own LED (the link state still shows while the link is down); boards that define `USBNIC_WSLED_STRIP_PIN` (RP2040-Zero: GP14, 60 LEDs) also drive an external strip, written by PIO + DMA in the background. `wsled.set` takes `color`, `brightness`, `pattern` (solid, blink, breathe, rainbow, chase), `period`, `count`, validates all of them before changing anything, and frames are rendered every 20 ms. Measured on RP2040: download 486.0 KB/s with the LEDs off and with a 60-LED rainbow running (no TX spills). Not tested with a real strip yet.

- **tapster**: the touch-tip driver of the owner's tapster project (plan §8, phase 2b), for latency tests on touch panels with a modified auto-clicker. The portable core (`tapster_core.c`, `tapster_proto.h`) is the tapster firmware's own code, brought in under Apache-2.0; behaviour and protocol are those of tapster firmware 0.2.0, and its host unit test runs in `make test`. The device is composite (layout `ncm+tapster-hid`, `CAFE:4002`): the network function plus tapster's vendor HID interface (interface 2, usage page `0xFF54`, 64-byte reports, 1 ms), so the tapster host tool keeps working. Pulse edges come from the port alarm, which runs entirely from RAM (its own handler on the timer registers, at the highest interrupt priority, above USB). While the tip is driven (pulse, train, held line, tip init, disarm), and for 1 s after any HID command (a clock sync is a burst of TIME commands), the app holds `usbnic_set_busy()`, so no flash write delays an edge or a sync sample. TIME_TX carries the time the USB interrupt reported the report delivered (`usbnic_usb_in_done_us()`, recorded in the core's `dcd_event_handler` wrap), not the time the main loop got to it: under network load the loop can be several ms late. Measured against the original firmware 0.2.0 on the same PC and port (tip unpowered): 50 ms pulses 50.003 ms (original 50.003–50.005), rises 1000.000 ms apart; clock-sync spread 13–34 µs idle and 14–47 µs while hosttest and a page loop load the network (original 15–38 µs idle). USB unmount releases everything, suspend stops endless trains and held lines (as the original), and before any reboot into the bootloader armed tips are switched off first. Pin map (RP2040-Zero, capability `TAPSTER`): pulse GP0, ON GP5, PLAY GP10 (open-drain), readback GP29, probe GP15; the tip is a 5 V circuit, wired through a level converter. **Wiring note:** with the interim BSS138 level converter, the clicker's pulse input is a transistor base behind 1 kΩ, which clamps near 0.7 V. A high GP0 sources about 2 mA through the BSS138's body diode into that base: that is how every tap is driven with this wiring, with this firmware and the original alike. The pad then sits at about 1.3–1.5 V and reads low, so `app.pins.pulse` shows `out` 1, `level` 0 during a pulse, with the tip powered or not; this is expected, not a fault (the page says so). With the tip unpowered the same current goes into the unpowered clicker; web taps are refused unless the tip is playing (below), HID pulses behave as in the original. The watchdog is 500 ms for this app (`watchdog_ms`), as in the original: a hung loop must not hold a touch. `/api/info` → `app.pins` shows the pins as read back from the hardware (`port_pin_state()`): pulse and probe driven or not, the level the CPU drives (`out`) and the pad level (`level`; they differ when the pin is loaded externally, e.g. GP0 into the level converter, see the wiring note), each button `released` (high-impedance), `pressed` (driven low) or `DRIVEN-HIGH` (must never happen), and the readback input; hosttest checks the safe state at rest. Before a bootloader reboot the app logs the read-back pins as its last step, and the core writes the log to the flight recorder, so that line is in `/api/bb1.txt` after the next boot. **Web actions** (step 3): `tapster.tap` (`width_ms`, 0.1 ms steps), `tapster.repeat` (`width_ms`, `period_ms`, `count` 0–255, 0 = until cancelled, or at most `max_s` seconds, 1–600, default 600: the device stops an endless train by itself, so a closed tab cannot leave the tip tapping), `tapster.arm` (TIP_INIT) and `tapster.disarm` (presses ON only on a tip the readback shows playing, then checks it stopped; never blind). They run on the same pulse scheduler as HID commands, inside the tapster core, and send no HID events. **One owner at a time:** while a web job drives the tip, HID PULSE, TIP_INIT, SET_LEVEL and ABORT on it answer `TP_BUSY` (GET_STATUS shows the tip busy); while the HID side drives it, a web start answers 409. `/api/info` → `app.owner` (`web`, `hid`, `none`), `pulses` and `last_width_us` (measured from the actual edges). A job ends by itself when its train or sequence ends; `POST /api/job/cancel` releases the tip inside the request handler; link down cancels it (`app.h` link policy). Limits on the device: width 0.1–6553.5 ms and at most the max press time, period above the width. With a readback line, `tapster.tap` and `tapster.repeat` answer 409 `tip not armed` unless the readback shows the tip playing (a pulse on a clicker that is off touches nothing); `unarmed=1` pulses anyway (scope, bench without a clicker); the page then disables Tap with the reason, and its Details section has the option. HID commands are unchanged. A web start sets the busy flag at once, before the flight recorder's turn in the same loop pass. Parameters are plain digits with a length limit (a value the parameter buffer truncated is refused, not misread). The page: a tip switch (on = `tapster.arm`, off = `tapster.disarm`, no confirmation) that shows "arming…" or "switching off…" while the job runs and otherwise follows the readback (alive), so it flips back by itself if arming fails or the tip stops; a pulse-width slider (20 ms–2 s, logarithmic, the range under 26 ms marked; a number field takes 0.1–2000 ms in 0.1 ms steps); Tap; and with "Repeat" a rate slider (0.5–25 touches/s) and a duration slider (1–500 s, with "about N touches"). The rate is capped live by the width: the period must exceed the width by at least 5 ms; the page shows "interval X ms, gap Y ms", warns under a 20 ms gap, lowers the rate when the width grows (and says so), and disables Start with the reason when no rate fits; it never sends a request the device would refuse for its values. A repeat run is `tapster.repeat` with `count=0` and `max_s` = the duration, so the device ends it even if the tab is closed; that end is reported as success. Status: touches (live), last measured width, tip state, owner; the controls are disabled with the reason while the HID tool owns the tip. Details: read-back pins, keep-alive state, the raw job, and the "pulse even if not armed" option (not remembered). Width, repeat, rate and duration are remembered in the browser. **HID host keep-alive** (protocol 0.2, feature bit `TP_FEAT_HOST_TIMEOUT`): `SET_HOST_TIMEOUT` (0x06, 200–60000 ms, 0 = off, the default and the state after power-on, a USB reset or unmount; any other value answers `BAD_ARG` and changes nothing, and every answer carries the timeout in force, so 0xFFFF reads it). While it is set, HID-owned open-ended activity (an endless PULSE train, or a PULSE, ON or PLAY line held by SET_LEVEL) is aborted with the same code as ABORT and a `SAFETY` event (reason `HOST_TIMEOUT`) when no HID OUT report of any kind has arrived for that long, so a host tool that dies cannot leave the tip tapping. The timeout outlives the client that set it (a killed tool leaves it on, by design), so a HID client that wants run-until-abort must set it to 0 first; hosttest does. Bounded trains, TIP_INIT and web jobs are not affected. Held ON and PLAY lines also get the max-press guard (`SAFETY` reason `MAX_PRESS`), ABORT releases them, and they count as busy. `/api/info` → `app.host_timeout_ms`, `app.host_timeouts`. Bench results against the original firmware: `docs/tapster-notes.md`.

## Diagnostics

- **Log ring** (8 KB): `/api/log`, streamed straight from the ring (bytes overwritten during a slow download come out as `~`).
- **USB trace**: `dcd_event_handler` and `dcd_edpt_stall` are wrapped at link time (`--wrap`), so every SETUP, bus reset, suspend and stall is captured in the ISR and logged from the main loop.
- **Flight recorder**: log snapshots in the port's recorder slots (rp2: last 64 KB of flash, 4 × 16 KB, one slot per boot, rotating), written page by page straight from the log ring (no staging buffer). Snapshots are written at 3, 8, 20 and 60 s after mount, and later whenever the log has grown (at most every 15 s, every 60 s after 16 writes, never while HTTP data is moving), always only after 700 ms without SETUP packets and at most 24 times per boot. Each file starts with the boot session and snapshot time. `/api/bb0.txt` … `bb3.txt` read them back (several downloads at once are fine: no shared state), so a session on a PC where the network never came up can be inspected later on another PC.
- **Software BOOTSEL**: token-protected `POST /api/bootsel` calls the app's `shutdown()`, writes the log to the flight recorder, then reboots into the UF2 bootloader; `make flash` uses it.

## Memory (`arm-none-eabi-size`, probe)

| Step | rp2040-zero text | bss | rp2350-nologo-usb text | bss |
|---|---|---|---|---|
| phase 1 (prototype layout, lwIP httpd) | 148 468 | 114 944 | 141 572 | 114 568 |
| phase 2 part 1 (own HTTP server) | 146 108 | 123 816 | 138 508 | 123 440 |
| phase 2 part 2 (app API, shell, actions) | 163 300 | 125 284 | 155 852 | 124 908 |
| phase 2 part 3 (port API, RAM diet) | 164 716 | 76 096 | 157 268 | 75 720 |

Part 1 added 5 × 1 KB request heads and a 1.5 KB fill buffer to bss; part 2 added mostly code (JSON writer, actions, the page shell embedded in flash). The part 3 RAM diet, with throughput unchanged (download ~503 KB/s, upload ~505 KB/s on RP2350):

| User | before | now | plan §3 target | note |
|---|---|---|---|---|
| lwIP heap (`MEM_SIZE`) | 32 KB | 20 KB | 16 KB | one connection needs `TCP_SND_BUF` = 8 MSS (6 MSS: download 412 KB/s) plus the 4 KB reserve; 16 KB gave 484 KB/s |
| pbuf pool | 16 × 1.5 KB | 8 × 1.5 KB | 8 | |
| log ring | 16 KB | 8 KB | 8 KB | |
| recorder staging buffer | 16 KB | 0 | 0 | written page by page from the ring |
| NTB buffers | 12.5 KB | 12.5 KB | 13 KB | |
| HTTP connections | 8.3 KB | 8.3 KB | — | 5 × (1 KB request head, 400 B response head, state) |
| rest (TinyUSB, lwIP pools, USB trace, stats, SDK) | ~14 KB | ~14 KB | ~13 KB | |
| **static total** | **~124 KB** | **~74 KB** | **≤ 64 KB** | |

On top of the static RAM: the C heap (`malloc`: the job's 4 KB upload ring, the 3 KB `/api/info` buffer, small response bodies), peak 12 KB in hosttest (`/api/info` → `heap_arena`), and the stack. On a 128 KB part this leaves ~40 KB for an app instead of the plan's 48 KB; the remaining levers (`MEM_SIZE` 16 KB at ~485 KB/s, fewer connections) are per-board settings for the STM32 port.

**Link-time budget** (`cmake/check_budget.cmake`, after every link): static RAM (`.data` + `.bss`) must stay within `USBNIC_CORE_RAM_KB` (80, `core/core.cmake`) + the app's `USBNIC_APP_RAM_KB` (default 8, `app.cmake`), and the image within the port's image slot. Each build prints both, e.g. `static RAM 76096 of 90112 B (84 %), image 164716 of 983040 B (16 %)`.

**lwIP heap peak per hosttest section** (RP2350, 20 KB heap; hosttest restarts the high-water mark with `POST /api/diag/reset-max` and fails if fewer than 2 KB stay free):

| Section | peak |
|---|---|
| link, page, DNS, mDNS, CSRF | 3.7 KB |
| HTTP server (incl. 3 concurrent recorder downloads, connection limit) | 17.6 KB |
| stalled connections | 16.0 KB |
| actions and jobs | 3.7 KB |
| page shell in Chromium (parallel requests) | 14.5 KB |
| throughput (one download at a time) | 13.0 KB |

The peak was 28.4 KB of 32 KB on RP2350 and 16–17 KB on RP2040 in part 2: concurrent downloads, each holding up to `TCP_SND_BUF` (11.7 KB) of copied data, and the faster chip fills its send buffers sooner. `malloc` is newlib's heap, not lwIP's (`MEM_LIBC_MALLOC 0`), so the large one-shot buffers never counted there.

## Tests

- `make test`: native unit tests (`tools/unittest`), built with ASan/UBSan and `-Werror`. Each test compiles the firmware's own source file: `dns_parse.c`, `http_guard.c`, `http_parse.c`, `json.c`, `ntb_validate.c`, `usb_layout.c` + `ncm_function.c` (the released configuration descriptor as golden bytes, every output buffer size from 0 up), and the tapster core (`apps/tapster/tapster_core.c`) with the tapster project's fake HAL and clicker model. The parser tests include a randomised mutation loop on exact-size heap buffers, so any out-of-bounds access fails the test.
- `tools/hosttest/hosttest.py`: Linux host regression test against an attached device (finds the device by itself; link/DHCP incl. the Android router rule as root, address and names, DNS, mDNS, page, `/api/info`, CSRF matrix, HTTP server behaviour incl. stalled connections, actions and jobs, the pages (`/system` controls only on `/system`, content types, the page CSP, `/system`'s version line and the app page's header in headless Chromium if installed), download CRC and throughput, upload, lwIP heap peak per section, optional reflash).
- `docs/windows-checklist.md`: the manual Windows run (T1–T11).
- Two devices on one PC (phase 2): probe (RP2350) and wsled (RP2040) behind one USB 2.0 hub, both hosttests at once: all checks pass, each with its own `/30`. Behind that hub upload measured 778 KB/s (device count 762 KB/s) against ~505 KB/s on a direct root port, download 488 against 503 KB/s; full-speed transfers through a high-speed hub's transaction translator are scheduled differently. Use a direct port for comparable throughput numbers.
