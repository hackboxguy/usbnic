# usbnic architecture

This describes the tree as of phase 1: the prototype has been moved into the core / port / app layout with no change in behaviour. Phase 2 adds the app API (`core/include/usbnic/app.h`) and the port API (`port.h`); until then some core files still call pico-sdk directly (listed below).

## Layers

```
apps/probe/        HTTP API + web page (embedded static files), app identity (app_config.h)
core/              USB-NCM device, network services, diagnostics, main loop
  usb/             descriptors + MS OS 2.0, patched NCM driver, NTB check, tusb_config.h
  net/             netif glue, DHCP/DNS/mDNS setup, own-name DNS, lwipopts.h
  http/            request header lookup, token/Host/Origin guard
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
| `blackbox_task()` | flight-recorder snapshots (flash write, interrupts off 100–250 ms) |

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
- **TX path**: if both IN NTBs are busy, spin in `tud_task()` for up to 5 ms, then queue (24 slots). A frame is dropped only if the queue is full or USB goes away; dropping on a timeout cost a TCP retransmission (~3 s) each time.

## HTTP and security

The core HTTP server (`core/http/http_server.c`, raw lwIP TCP API; request parser `http_parse.c`, unit-tested) serves the page and the API. Static files are embedded at build time (`usbnic_embed_files()`) and sent from flash without copying. **Every** request, GET included, must carry an allowed `Host` (the device IP, `<host>.local`, `<host>.usb`, the alias; optional `:port`); otherwise 403, which defeats DNS rebinding. Every state-changing request is a POST that must also carry the per-boot 128-bit token (`X-Probe-Token`, which the page reads from `GET /api/session`) **and**, if present, an `Origin` of `http://<allowed host>`. POST bodies are streamed with TCP window back-pressure, never buffered. Other methods get 405. No response carries CORS headers, so a cross-origin request with the token header fails at the preflight. The verdict is `http_csrf_verdict()` in `core/http/http_guard.c` (unit-tested).

## Diagnostics

- **Log ring** (16 KB): `/api/log`.
- **USB trace**: `dcd_event_handler` and `dcd_edpt_stall` are wrapped at link time (`--wrap`), so every SETUP, bus reset, suspend and stall is captured in the ISR and logged from the main loop.
- **Flight recorder**: log snapshots in the last 64 KB of flash, one 16 KB slot per boot, rotating. Snapshots are written at 3, 8, 20 and 60 s after mount, and later whenever the log has grown (at most every 15 s, every 60 s after 16 writes, never while HTTP data is moving), always only after 700 ms without SETUP packets and at most 24 times per boot. Each file starts with the boot session and snapshot time. `/api/bb0.txt` … `bb3.txt` read them back, so a session on a PC where the network never came up can be inspected later on another PC.
- **Software BOOTSEL**: token-protected `POST /api/bootsel` reboots into the UF2 bootloader; `make flash` uses it.

## Memory (phase 1, `arm-none-eabi-size`)

| Image | text | bss |
|---|---|---|
| probe / rp2040-zero | 148 468 | 114 944 |
| probe / rp2350-nologo-usb | 141 572 | 114 568 |

Within 0.3 % of the prototype. The phase 2 RAM diet targets a core of ≤ 64 KB (plan §3).

## Tests

- `make test`: native unit tests (`tools/unittest`), built with ASan/UBSan and `-Werror`. Each test compiles the firmware's own source file: `dns_parse.c`, `http_guard.c`, `ntb_validate.c`. Each includes a randomised mutation loop on exact-size heap buffers, so any out-of-bounds read fails the test.
- `tools/hosttest/hosttest.py`: Linux host regression test against an attached device (link/DHCP, DNS, mDNS, page, `/api/info`, CSRF matrix, download CRC and throughput, upload, optional reflash).
- `docs/windows-checklist.md`: the manual Windows run (T1–T11).
