# usbnic

Driverless USB-network firmware for small USB dongles.

A usbnic device plugs into a PC and appears as a **USB network adapter** (CDC-NCM). Windows 10 (2004+), Windows 11 and Linux all have an in-box NCM driver. So there is **no driver install and no admin rights**, and it works on managed PCs. The device runs its own DHCP server, DNS and mDNS, plus a small web server: open `http://<app>.usb/` or `http://<app>-xxxx.local/` in a browser and the device's UI is there.

Each **app** turns a dongle into a specific tool (diagnostics, JTAG, CAN, I2C/SPI bridges, LED control, …). All apps share one core and build for several **boards**.

> **Status: phase 2 in progress.** The `probe` diagnostics app builds for both reference boards. It is the prototype that passed driverless tests on managed Windows 11 PCs and Linux, now on the usbnic core with its own HTTP server and the app API (actions, jobs, data sources). The USB IDs (`CAFE:4001`, a test VID) and names are still the prototype's; phase 2 replaces them. See [docs/implementation-plan.md](docs/implementation-plan.md) and [docs/architecture.md](docs/architecture.md).

## Quick start

```sh
git clone https://github.com/hackboxguy/usbnic.git
cd usbnic
git submodule update --init        # not --recursive: pico-sdk's own submodules aren't needed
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

Images are written to `out/usbnic-<app>-<board>-<version>.uf2`.

Requirements (Linux): `arm-none-eabi-gcc` with newlib, CMake ≥ 3.13, Ninja (optional) or make, a host C/C++ compiler and git. The first build fetches and compiles `picotool` once (pico-sdk pins its version) into `build/_picotool`. To use another pico-sdk checkout: `make PICO_SDK_PATH=/path/to/pico-sdk`.

## Flash and test (Linux)

```sh
make flash                                   # newest image for the attached board
make flash UF2=out/usbnic-probe-rp2040-zero-<version>.uf2
tools/hosttest/hosttest.py                   # DHCP, DNS, mDNS, page, CSRF, throughput
```

`make flash` asks running usbnic firmware to reboot into its bootloader (token-protected `POST /api/bootsel`). Otherwise hold BOOT and tap RESET. It picks the image for the chip the bootloader reports and refuses a UF2 built for the other chip. Mounting the bootloader drive uses `sudo`.

Then open `http://192.168.7.1/`, `http://probe.usb/` or `http://fpga-probe-xxxx.local/`. Windows: see [docs/windows-checklist.md](docs/windows-checklist.md) and [docs/windows-notes.md](docs/windows-notes.md).

**Android** (USB-C phones): the page works, but only with **Wi-Fi and mobile data switched off**. Android otherwise keeps its own network as the default and does not send browser traffic to the dongle. See [docs/android-notes.md](docs/android-notes.md).

## Boards

| Board | Chip | Status |
|---|---|---|
| `rp2040-zero` | RP2040 (Waveshare RP2040-Zero) | reference board |
| `rp2350-nologo-usb` | RP2350A (USB-A stick, 4 MB flash) | reference board |
| STM32F411 "Black Pill" | STM32F411 | planned (phase 8) |

A board is described by `boards/<name>/board.cmake` (port, chip, RAM/flash, capabilities) and `board.h`. An app lists the capabilities and RAM it needs in `apps/<name>/app.cmake`, and the build refuses combinations that cannot work.

## Repository layout

```
apps/<app>/        app code, web pages, app.cmake (requirements)
boards/<board>/    board description
ports/<port>/      chip-family support (rp2 = pico-sdk for RP2040/RP2350)
core/              shared USB-network core: USB-NCM, DHCP/DNS/mDNS, HTTP server, app API, page shell, diagnostics
cmake/             board/app matching, version stamp, combination list
third_party/       pinned submodules: pico-sdk 2.3.1, TinyUSB 0.18.0, lwIP 2.2.1
tools/hosttest/    Linux host regression test against an attached device
tools/unittest/    native unit tests
tools/flash.sh     flashing front-end (software BOOTSEL)
docs/              implementation plan and design notes
```

## License

Apache-2.0, see [LICENSE](LICENSE). Third-party components keep their own licenses, see [NOTICE](NOTICE).
