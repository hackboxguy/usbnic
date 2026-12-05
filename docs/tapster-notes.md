<!-- SPDX-License-Identifier: Apache-2.0 -->
# tapster app: bench results

Results for the `tapster` app (plan §8, phase 2b) on the bench: an RP2040-Zero dongle, a modified
auto-clicker as the touch tip (powered), a touch panel, and a Raspberry Pi as the host, with the
interim level-converter wiring (see the wiring note in `architecture.md`). Image `0.0.0-g205936a7`.
The baselines are the original tapster firmware 0.2.0 on the same bench.

## HID (tapster host tool), against 0.2.0

| Item | usbnic tapster | 0.2.0 baseline |
|---|---|---|
| `info` | same as 0.2.0 apart from the build | |
| `init` from OFF | armed (verified) | armed (verified) |
| 10 × 50 ms every 1000 ms | widths 50.003–50.004 ms, intervals 999.995–1000.000 ms | 50.003–50.005 ms |
| 50 × 20 ms every 100 ms | widths 20.003–20.004 ms, intervals 99.999–100.001 ms | 20.003–20.004 ms |
| clock sync × 10 | all succeed, spread 11.3–30.3 µs, round trip 2.14–2.97 ms | spread 10–30 µs |
| drift | +19.67 ppm (host just booted, NTP still slewing) | +23 to +33 ppm |
| latency, 100 × 50 ms | 100/100 matched; tip down to touch: min 30.05, median 34.25, p95 38.23, max 38.78 ms | 30.1 / 34.7 / 37.8 / 38.7 ms |
| endless train, abort | stops | stops |
| max press | released at 10 s | released at 10 s |

## Web actions (HTTP API from the host, touches counted on the panel's input device)

| Step | Result |
|---|---|
| `tapster.arm` | "armed (readback toggling)"; armed and alive; no stray touches during or after |
| `tapster.tap` 50 ms | one touch each time; measured width 50.003–50.004 ms |
| `tapster.repeat` 20 × 40 ms / 200 ms | 20 touches |
| `tapster.repeat` 100 × 50 ms / 200 ms | 100 of 100 touches; last width 50.003 ms |
| endless 40 ms / 200 ms | owner `web`; a second start 409; cancel 200, pulse line low right after, no touches after cancel |
| endless with `max_s=5` | stopped by itself at 5.2 s: "stopped at the 5 s limit for endless trains" |
| `tapster.disarm` | "disarmed (tip stopped)"; not armed, not alive. Again: "the tip was not playing: nothing pressed" |
| pins | safe at every read |

Finding from this run: after a disarm, `tapster.tap` still reported PASS for a pulse that touched
nothing (the clicker was off). Web taps are now refused with 409 `tip not armed` unless the
readback shows the tip playing (`unarmed=1` overrides).

## Pulse line level

With the tip powered and armed, a high pulse line reads `out` 1, `level` 0. This is the wiring, not a
fault: the converter's body diode feeds the clicker's input transistor, which clamps the line near
0.7 V, so the pad sits at about 1.3–1.5 V (to be confirmed with a meter).

## Still open

- Unplug during a train with the tip powered.
- The composite device on the managed work PC (step 4).
- Loop time on the bench: before the recorder change, `/api/info` showed a 156 ms main-loop pass
  (the flight-recorder write) and an 86 ms USB event latency. To be measured again with the
  stepped recorder write.
