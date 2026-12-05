# usbnic architecture

This describes the tree during phase 2. Phase 1 moved the prototype into the core / port / app layout; phase 2 so far added the own HTTP server and the app API (`core/include/usbnic/app.h`). The port API (`port.h`) follows in part 3; until then some core files still call pico-sdk directly (listed below).

## Layers

```
apps/probe/        probe.c (usbnic_app: test routes, actions), www/ page, app identity (app_config.h)
core/              USB-NCM device, network services, diagnostics, main loop
  include/usbnic/  public headers for apps: app.h (app, actions, data source), http.h, json.h
  app/             core routes (/api/session, info, log, bbN, bootsel, csrf-check), actions + jobs, app glue
  ui/              shared page shell, served to every app: usbnic.js, usbnic.css
  usb/             descriptors + MS OS 2.0, patched NCM driver, NTB check, tusb_config.h
  net/             netif glue, DHCP/DNS/mDNS setup, own-name DNS, lwipopts.h
  http/            HTTP server, request parser, token/Host/Origin guard, JSON writer
  diag/            log ring, stats, USB trace, flight recorder
ports/rp2/         pico-sdk: WS2812 LED (PIO), libraries, flashing (flash.sh)
boards/<board>/    board.cmake (port, chip, RAM/flash, capabilities), board.h
third_party/       pico-sdk, TinyUSB, lwIP (pinned submodules)
```

One build is one app for one board. `CMakeLists.txt` loads the board and app descriptions, rejects combinations whose requirements don't match, then lets the port set up its SDK and calls, in order, `usbnic_port_configure`, `usbnic_core_configure` and `usbnic_app_configure` on the single `usbnic` executable target.

**Header lookup.** Core files include `usbnic_config.h`, which includes the app's `app_config.h` (USB IDs, strings, hostname prefix, DNS alias, token header name) and declares the device identity (`g_ids`) derived from the chip's unique ID. Board specifics (`USBNIC_LED_*`) come from `boards/<board>/board.h`.

**Still pico-sdk specific in core** (to move behind the port API in phase 2): `main.c` (watchdog, `reset_usb_boot`), `net_services.c` (unique ID, RNG, watchdog reset reason), `logring.c` (time, optional UART), `blackbox.c` (flash slots via `XIP_BASE`), `usbtrace.c` (critical sections), `ncm_device.c` (`time_us_32` for the profile timer and IN busy time).

## Main loop

Bare metal, `NO_SYS=1`, single core (core 1 is reserved for apps, plan §5.5). Each pass:

| Step | What |
|---|---|
| `tud_task()` | TinyUSB device stack: control requests, NCM transfers |
| `usbtrace_task()` | log USB events captured in the ISR (SETUP, reset, stall) |
| `net_glue_poll()` | received frames into lwIP; queued TX frames out |
| `ncm_profile_task()` | NTB profile fallback timer |
| `sys_check_timeouts()` | lwIP timers (TCP, DHCP server, mDNS) |
| `net_services_task()` | lease watch, DHCP/DNS logging |
| `led_task()` | status LED |
| `blackbox_task()` | flight-recorder snapshots (flash write, interrupts off 100–250 ms; not while the app is busy) |
| `app_glue_task()` | network state → the app's `on_net()`, the app's `task()`, resume paused uploads |

The watchdog (2 s) is fed once per pass. `/api/info` reports `loops_per_s`, the longest pass (`loop_max_us`) and the longest time per step (`loop_part_max`).

## USB

One configuration, an IAD with CDC-NCM: notification EP 0x81 (64 B, interrupt), data EP 0x02 OUT / 0x82 IN (64 B bulk). `bcdUSB` 2.01 with a BOS descriptor whose MS OS 2.0 set gives the function the compatible ID `WINNCM`, so Windows 10 2004+ and 11 bind the in-box `UsbNcm.sys` without a driver package.

`core/usb/ncm_device.c` is TinyUSB 0.18.0's NCM driver with the fixes Windows needs (markers `PROBE` and `USBNIC`): it answers every NCM 1.0 class request instead of stalling, honours `SetNtbInputSize`, re-sends the "connected" notification on every `SetInterface(alt 1)`, and cycles NTB parameter profiles: if the host does not select alt 1 within 2.5 s of `GetNtbParameters`, the device re-enumerates with the next profile (P0 3020 B / divisor 4 / 6 datagrams, then P1 3200 B / divisor 4). It is registered as an application driver; the SDK's copy stays compiled out (`CFG_TUD_NCM 0`).

Received NTBs are checked by `ncm_ntb_validate()` (`core/usb/ntb_validate.c`) before any datagram is handed on. This is the host-controlled input on the USB side and is unit-tested.

## Network

- Device `192.168.7.1/24`, host `192.168.7.2` (phase 1, as the prototype; plan §7.2 changes this to a UID-derived /30 in phase 2).
- **MAC addresses**: both derived from the chip UID. The device side (lwIP) is locally administered (`02:…`). The host side (`iMACAddress`) has the locally-administered bit clear (`00:…`), so Linux names the adapter `eth*` instead of `usb*`; Android only manages `eth*` adapters on some versions and vendor images ([android-notes.md](android-notes.md)).
- **DHCP** (`dhserver.c` from TinyUSB): one lease. The router option (default route) is sent **only** when the DHCP vendor class (option 60) starts with `android-dhcp`; Windows, Linux and every other client get none, so their default route is never touched. An lwIP IPv4 input hook (`usbnic_ip4_input_hook()` in `net_services.c`) logs each request's vendor class and sets the router per request. `hosttest.py` (as root) checks the rule with simulated DISCOVERs.
- **DNS** (`dns_own.c`, parser in `dns_parse.c`): answers A for `<host>.usb`, `<host>.local` and the app alias (`probe.usb`). Other names get **REFUSED** (never NXDOMAIN, never forwarded), so the host moves on to its real DNS and caches nothing negative.
- **mDNS** (lwIP): `<host>.local`.
- **TX path**: if both IN NTBs are busy, spin in `tud_task()` for up to 5 ms (draining queued frames first, in order), then queue (24 slots). A frame is dropped only if the queue is full or USB goes away; dropping on a timeout cost a TCP retransmission (~3 s) each time. Until phase 2 the spin ran only while the queue was empty, so a single 5 ms hiccup during a long download sent every later frame through the queue, drained only from the main loop at ~300 KB/s instead of 500 KB/s (triggered by the page polling `/api/info`). `/api/info` → `txq_spills` counts frames that had to be queued.

## HTTP and security

The core HTTP server (`core/http/http_server.c`, raw lwIP TCP API; request parser `http_parse.c`, unit-tested) serves the page and the API. Static files are embedded at build time (`usbnic_embed_files()`) and sent from flash without copying. **Every** request, GET included, must carry an allowed `Host` (the device IP, `<host>.local`, `<host>.usb`, the alias; optional `:port`); otherwise 403, which defeats DNS rebinding. Every state-changing request is a POST that must also carry the per-boot 128-bit token (`X-Probe-Token`, which the page reads from `GET /api/session`) **and**, if present, an `Origin` of `http://<allowed host>`. POST bodies are streamed with TCP window back-pressure, never buffered. Other methods get 405. No response carries CORS headers, so a cross-origin request with the token header fails at the preflight. The verdict is `http_csrf_verdict()` in `core/http/http_guard.c` (unit-tested).

## App API

`core/include/usbnic/app.h`. One app per image: the app defines `const usbnic_app_t usbnic_app` with `name` and the callbacks `init` (register routes and actions), `task` (every pass, must not block more than ~1 ms), `on_net` (`DOWN`, `USB_MOUNTED`, `LINK_UP`, `LEASED`), `shutdown` (before any reboot: leave pins and buses safe) and `info_json` (fields inside `"app":{…}` of `/api/info`). USB identity stays compile-time in `app_config.h`.

**Handlers never block.** A GET handler, and a POST's `end(r, true)`, must set exactly one response before returning (otherwise 500). Anything longer is an **action**: registered once with an id, a title and flags (`NEEDS_SOURCE`, `WRITES_TARGET`), started by `POST /api/action/<id>` (token-guarded like every POST), answered at once (`{"ok":true,"job":N,"state":…}`), run from the app's `task()`, reporting with `usbnic_action_progress()` / `usbnic_action_done()`. One job runs at a time; a second start gets 409 with the running job's id. `GET /api/job` is cheap to poll, and the last result stays until the next job starts. `POST /api/job/cancel`, an aborted upload or the link going down call the action's `cancel()` and end the job as failed. `GET /api/actions` lists the actions and flags so a UI can ask for confirmation before `WRITES_TARGET` ones.

**Data source.** An action reads bulk data through `usbnic_source_read()` / `_size()` / `_state()` (`MORE`, `END`, `FAILED`), never from HTTP. Today the source is the body of the starting POST, streamed through a 4 KB ring: when the ring is full the TCP window stays closed, so the upload runs at the speed the action reads (probe's `probe.consume` test: ~485 KB/s at no work, paced by `work=4000` to ~260 KB/s). A stored file (phase 7) will implement the same calls.

**API version.** `/api/session` and `/api/info` carry `"api": 1` (`USBNIC_API_VERSION`) and the app name, for the page, scripts and a companion app.

**Page shell.** `core/ui/usbnic.js` and `usbnic.css` are embedded into every app (`usbnic_app_www()`; an app file of the same name overrides). The shell loads `/api/session`, shows the firmware identity in the page header (app, `fw_build`, board, chip, build date, API version), the device table, proxy check, log, the actions and the running job, and a reboot-to-bootloader button. The app's own script adds its sections (`usbnic.start({rows})`, `usbnic.api()` adds the token to POSTs).

## Diagnostics

- **Log ring** (16 KB): `/api/log`.
- **USB trace**: `dcd_event_handler` and `dcd_edpt_stall` are wrapped at link time (`--wrap`), so every SETUP, bus reset, suspend and stall is captured in the ISR and logged from the main loop.
- **Flight recorder**: log snapshots in the last 64 KB of flash, one 16 KB slot per boot, rotating. Snapshots are written at 3, 8, 20 and 60 s after mount, and later whenever the log has grown (at most every 15 s, every 60 s after 16 writes, never while HTTP data is moving), always only after 700 ms without SETUP packets and at most 24 times per boot. Each file starts with the boot session and snapshot time. `/api/bb0.txt` … `bb3.txt` read them back, so a session on a PC where the network never came up can be inspected later on another PC.
- **Software BOOTSEL**: token-protected `POST /api/bootsel` calls the app's `shutdown()`, then reboots into the UF2 bootloader; `make flash` uses it.

## Memory (phase 1, `arm-none-eabi-size`)

| Image | text | bss |
|---|---|---|
| probe / rp2040-zero | 148 468 | 114 944 |
| probe / rp2350-nologo-usb | 141 572 | 114 568 |

Within 0.3 % of the prototype. The phase 2 RAM diet targets a core of ≤ 64 KB (plan §3).

## Tests

- `make test`: native unit tests (`tools/unittest`), built with ASan/UBSan and `-Werror`. Each test compiles the firmware's own source file: `dns_parse.c`, `http_guard.c`, `http_parse.c`, `json.c`, `ntb_validate.c`. Each includes a randomised mutation loop on exact-size heap buffers, so any out-of-bounds read fails the test.
- `tools/hosttest/hosttest.py`: Linux host regression test against an attached device (link/DHCP incl. the Android router rule as root, DNS, mDNS, page, `/api/info`, CSRF matrix, HTTP server behaviour incl. stalled connections, actions and jobs, the page shell's version line in headless Chromium if installed, download CRC and throughput, upload, optional reflash).
- `docs/windows-checklist.md`: the manual Windows run (T1–T11).
