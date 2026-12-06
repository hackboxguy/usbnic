# usbnic

Driverless USB-network firmware for small USB dongles.

A usbnic device plugs into a PC and appears as a **USB network adapter** (CDC-NCM). Windows 10 (2004+), Windows 11 and Linux all have an in-box NCM driver. So there is **no driver install and no admin rights**, and it works on managed PCs. The device runs its own DHCP server, DNS and mDNS, plus a small web server: open `http://<app>.usb/` or `http://<app>-xxxx.local/` in a browser and the device's UI is there.

Each **app** turns a dongle into a specific tool (diagnostics, JTAG, CAN, I2C/SPI bridges, LED control, …). All apps share one core and build for several **boards**.

> **Status: phase 2 in progress.** The `probe` diagnostics app builds for both reference boards. It is the prototype that passed driverless tests on managed Windows 11 PCs and Linux, now on the usbnic core with its own HTTP server, the app API (actions, jobs, data sources) and the port API. Names and addressing are final; the USB IDs are still a test VID (`CAFE:4001`) until a pid.codes PID is granted. The renamed device has not yet been retested on managed Windows PCs. See [docs/implementation-plan.md](docs/implementation-plan.md) and [docs/architecture.md](docs/architecture.md).

## Quick start

```sh
git clone https://github.com/hackboxguy/usbnic.git
cd usbnic
git submodule update --init        # not --recursive: of pico-sdk's own submodules only mbedtls is needed:
git -C third_party/pico-sdk submodule update --init --depth 1 lib/mbedtls   # picotool hashes RP2350 images
make                               # all supported app x board combinations -> out/
```

| Command | Builds |
|---|---|
| `make` | every supported app × board combination |
| `make APP=probe` | one app, for every board it supports |
| `make APP=probe BOARD=rp2350-nologo-usb` | one image |
| `make list` | the supported combinations |
| `make test` | native unit tests (host compiler, ASan/UBSan) |
| `make flash` | flash the attached board (see below) |
| `make clean` | removes `build/` and `out/` |

Images are written to `out/usbnic-<app>-<board>-<version>.uf2`. Each build also checks the RAM and flash budget and prints it. A `.uf2` in `out/` is an install UF2: it writes the partition table (RP2350) or the boot stage (RP2040) and puts the image in slot A, whatever the board held before (see [docs/architecture.md](docs/architecture.md#flash-layout-and-firmware-slots)). Next to it, `out/usbnic-<app>-<board>-<version>.fw` is the update file for a running device: `tools/fwupdate.py out/<file>.fw` (or the System page) writes it into the other slot and restarts into it on trial; a device nobody talks to within 120 s after that goes back to the old firmware, by design ([details](docs/architecture.md#firmware-update)). RP2040 boards update the same way (through a small boot stage in front of the two slots).

**Version.** The version comes from git (`git describe --tags`). A source archive has no git metadata: `git archive` and GitHub's source downloads fill in the `VERSION` file automatically. For any other copy, pass the version in: `make USBNIC_VERSION=1.2.3` (and set `SOURCE_DATE_EPOCH` for the build date). Without either, the image says `0.0.0-unknown` and 1970, and the build warns; never release such an image. `picotool info -a <file.uf2>` or `strings <file.bin> | grep usbnic-id:` shows what an image is.

Requirements (Linux): `arm-none-eabi-gcc` with newlib, CMake ≥ 3.13, Ninja (optional) or make, a host C/C++ compiler and git. The first build fetches and compiles `picotool` once (pico-sdk pins its version) into `build/_picotool`. To use another pico-sdk checkout: `make PICO_SDK_PATH=/path/to/pico-sdk`.

## Flash and test (Linux)

```sh
make flash                                   # newest image for the attached device's board and app
make flash UF2=out/usbnic-probe-rp2040-zero-<version>.uf2
tools/hosttest/hosttest.py                   # DHCP, DNS, mDNS, page, CSRF, the app, throughput (probe)
tools/hosttest/hosttest.py --fw A.fw B.fw   # also the firmware update, there and back
```

`make flash` finds a running usbnic device, reads its board and app, and asks it to reboot into its bootloader (token-protected `POST /api/bootsel`). It refuses an image built for another board (`FORCE=1` overrides). A board without running usbnic firmware: hold BOOT and tap RESET (or hold BOOT while plugging it in); the image is then chosen by the chip the bootloader reports. Mounting the bootloader drive uses `sudo`. On RP2350 boards it drops only install UF2s. Older RP2350 UF2s (built before the A/B layout) hang an A/B board; recover with BOOT and an install UF2 ([details](docs/architecture.md#flash-layout-and-firmware-slots)).

Then open `http://probe.usb/` or `http://probe-xxxx.local/` (`xxxx`: the last 4 hex digits of the chip ID). Each device has its own address, a `/30` derived from its chip ID (`10.2xx.yyy.1`; the PC gets `.2`), so several devices can be plugged in at once; with two of the same app, use the `<app>-xxxx` names. Windows: see [docs/windows-checklist.md](docs/windows-checklist.md) and [docs/windows-notes.md](docs/windows-notes.md).

**Android** (USB-C phones): the page works, but only with **Wi-Fi and mobile data switched off**. Android otherwise keeps its own network as the default and does not send browser traffic to the dongle. See [docs/android-notes.md](docs/android-notes.md).

## Apps

| App | What it does |
|---|---|
| `probe` | diagnostics: link, names, throughput and CSRF self-tests, flight recorder; the regression reference |
| `wsled` | WS2812 LEDs: colour, brightness and patterns from the page or `POST /api/action/wsled.set` (the board's LED, plus a strip on GP14 of the RP2040-Zero) |
| `can` | CAN interface for the attached PC: slcan over TCP port 3333 (python-can `socket://`, SocketCAN through socat + slcand), the bus state on the page; MCP2515-compatible controller on SPI (rp2350-can; tested against a second CAN node up to 1 Mbit/s) |
| `tapster` | touch-tip driver for touch-panel latency tests (from the tapster project): taps and trains from the page or `POST /api/action/tapster.repeat`, and its HID interface next to the network for the tapster host tool; RP2040-Zero |

## Boards

| Board | Chip | Status |
|---|---|---|
| `rp2040-zero` | RP2040 (Waveshare RP2040-Zero) | reference board |
| `rp2350-nologo-usb` | RP2350A (USB-A stick, 4 MB flash) | reference board |
| `rp2350-can` | RP2350A with an MCP2515-compatible CAN controller (XL2515, 16 MHz) and transceiver, 4 MB flash | tested on hardware (CAN up to 1 Mbit/s, updates, regulator in PWM mode) |
| STM32F411 "Black Pill" | STM32F411 | planned (phase 8) |

A board is described by `boards/<name>/board.cmake` (port, chip, RAM/flash, capabilities) and `board.h`. An app lists the capabilities and RAM it needs in `apps/<name>/app.cmake`, and the build refuses combinations that cannot work.

## Repository layout

```
apps/<app>/        app code, web pages, app.cmake (requirements)
boards/<board>/    board description
ports/<port>/      chip-family support (rp2 = pico-sdk for RP2040/RP2350)
core/              shared USB-network core: USB-NCM, DHCP/DNS/mDNS, HTTP server, app API, page shell and /system, diagnostics
cmake/             board/app matching, version stamp, combination list
third_party/       pinned submodules: pico-sdk 2.3.1, TinyUSB 0.18.0, lwIP 2.2.1
tools/hosttest/    Linux host regression test against an attached device
tools/unittest/    native unit tests
tools/flash.sh     flashing front-end (finds the device, software BOOTSEL, board check)
tools/fwtool.py    firmware files: RP2350 install UF2, .fw update file (build-time)
tools/fwupdate.py  firmware update over the web API, reports the outcome
docs/              implementation plan and design notes
```

## License

Apache-2.0, see [LICENSE](LICENSE). Third-party components keep their own licenses, see [NOTICE](NOTICE).
