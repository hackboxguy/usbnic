# usbnic

Driverless USB-network firmware for small USB dongles.

A usbnic device plugs into a PC and appears as a **USB network adapter** (CDC-NCM). Windows 10 (2004+), Windows 11 and Linux all have an in-box NCM driver. So there is **no driver install and no admin rights**, and it works on managed PCs. The device runs its own DHCP server, DNS and mDNS, plus a small web server: open `http://<app>.usb/` or `http://<app>-xxxx.local/` in a browser and the device's UI is there.

Each **app** turns a dongle into a specific tool (diagnostics, JTAG, CAN, I2C/SPI bridges, LED control, …). All apps share one core and build for several **boards**.

> **Status: phase 0 (repository bootstrap).** The build system, pinned dependencies and CI are in place. The firmware itself arrives in phase 1, a migration of a working prototype that passed driverless tests on managed Windows 11 PCs and Linux. See [docs/implementation-plan.md](docs/implementation-plan.md).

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
| `make test` | native unit tests (host compiler) |
| `make clean` | removes `build/` and `out/` |

Images are written to `out/usbnic-<app>-<board>-<version>.uf2`.

Requirements (Linux): `arm-none-eabi-gcc` with newlib, CMake ≥ 3.13, Ninja (optional) or make, a host C/C++ compiler and git. The first build fetches and compiles `picotool` once (pico-sdk pins its version) into `build/_picotool`. To use another pico-sdk checkout: `make PICO_SDK_PATH=/path/to/pico-sdk`.

## Boards

| Board | Chip | Status |
|---|---|---|
| `rp2040-zero` | RP2040 (Waveshare RP2040-Zero) | reference board |
| `rp2350-nologo-usb` | RP2350A (USB-A stick, 4 MB flash) | reference board |
| STM32F411 "Black Pill" | STM32F411 | planned (phase 6) |

A board is described by `boards/<name>/board.cmake` (port, chip, RAM/flash, capabilities) and `board.h`. An app lists the capabilities and RAM it needs in `apps/<name>/app.cmake`, and the build refuses combinations that cannot work.

## Repository layout

```
apps/<app>/        app code, web pages, app.cmake (requirements)
boards/<board>/    board description
ports/<port>/      chip-family support (rp2 = pico-sdk for RP2040/RP2350)
core/              shared USB-network core (from phase 1)
cmake/             board/app matching, version stamp, combination list
third_party/       pinned submodules: pico-sdk 2.3.1, TinyUSB 0.18.0, lwIP 2.2.1
tools/unittest/    native unit tests
docs/              implementation plan and design notes
```

## License

Apache-2.0, see [LICENSE](LICENSE). Third-party components keep their own licenses, see [NOTICE](NOTICE).
