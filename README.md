# APRS Interface V1 – ESP32 APRS tracker for a radio's data port

A stand-alone APRS station for an ordinary FM radio with a 6-pin mini-DIN **DATA** port
(built for the Kenwood TM-V71E; also run with an Icom IC-2SE through a TRRS adapter):
GNSS tracker, digipeater and message terminal at 1200 baud, on an ESP32 with its own
small interface board.

**Principle:** all APRS work happens in the tracker. Phones and tablets only *show* it –
through the tracker's own web interface or an app over Bluetooth LE. No PC, no external
TNC and no cloud service is needed to run it.

> This is a fork of [nakhonthai/ESP32APRS_Audio](https://github.com/nakhonthai/ESP32APRS_Audio)
> by Somkiat Nakhonthai (HS5TQA), GPLv3. The original README is kept as
> [README_upstream.md](README_upstream.md). Branch **`v2-psram`** is the active one.

📄 One-page overview (Swedish, PDF): [docs/APRS_Interface_V1_onepager.pdf](docs/APRS_Interface_V1_onepager.pdf)

---

## Status (December 2026, firmware 2.49)

- Running as a fixed station since 2026-12-23 (IC-2SE, rubber duck in a window), digipeated
  by a TM-D710 with its built-in TNC.
- Verified on hardware: GNSS fix and beacons, RX decoding, digipeat via another station,
  messages with ACK (against APRSIS32), BLE to **APRS Mobile** (iOS), OTA update from GitHub.
- Longest run without restart: 66 h on 2.46.
- Not yet tested: the TM-V71E itself, and the tracker's own digipeater on a live network.

## Hardware (board r0.3)

| Part | Details |
|---|---|
| MCU | ESP32-DevKitC-VE (WROVER-E: 2 × 240 MHz, 8 MB flash, 8 MB PSRAM), socketed |
| GNSS | ATGM336H-5N31 (GPS + BeiDou), UART1 9600 8N1, SMA antenna |
| RX audio | radio PR1 (pin 5) → audio transformer → RV2 (level) → ADC **GPIO36** |
| TX audio | internal DAC **GPIO26** → RV1 (level) → transformer → PKD (pin 1) |
| PTT | **GPIO32**, active high → optocoupler LTV-357T → PKS (pin 3) |
| GNSS UART | RX GPIO18, TX GPIO19 |
| Isolation | radio ground galvanically separated (SM-LP-5001E transformers, 0 Ω bypass option) |
| PCB | 82 × 70 mm, 2 layers, single-sided SMD, assembled by JLCPCB, four M3 holes |

**Radio connector:** footprint for a mini-DIN-6 (J4, checked against the Same Sky datasheet).
On r0.3 a panel-mounted TRRS jack is wired to the J4 pads in Digirig order
(T = RX audio, R1 = TX audio, R2 = PTT, S = ground), so a Digirig cable fits.

Practical notes from bring-up:

- **Measure your cable.** A home-made adapter turned out mirrored (pins 1↔2, 3↔4, 5↔6).
- RX level: good between −30 and −15 dBV; the ADC clips at about −13 dBV.
- TX level (RV1) was set with an SDR, using the Bessel null of the carrier.
- Keep the antenna away from the board – 15 cm gave corrupted reception, 50 cm was fine.

Board files (KiCad, Gerber, BOM, CPL) are not in this repository; ask SM0TGY.

## Firmware – what this fork adds

**Platform.** Arduino core 3.1.3 as a component of **ESP-IDF 5.3.2** (pioarduino hybrid
build). ESP-IDF is rebuilt with its own `custom_sdkconfig`: Wi-Fi/lwIP and mbedTLS buffers
in PSRAM, `malloc` above 1 kB to PSRAM, the modem's audio buffers explicitly in internal
RAM. Measured on v2.0: 82 kB free internal heap with Wi-Fi + BLE + web running (1.x: 58–60 kB).

**Modem.** AFSK 1200 (Bell 202) and AX.25/HDLC from the upstream code (credit
[vp-digi](https://github.com/sq8vps/vp-digi)). Audio now runs over **I2S0 DMA**: TX through
the DAC at 38 400 samples/s, RX via `adc_continuous` at 28 800 → 9 600 samples/s.

- The ADC/DAC interrupts must be IRAM-safe (`CONFIG_ADC_CONTINUOUS_ISR_IRAM_SAFE`,
  `CONFIG_DAC_ISR_IRAM_SAFE`), or the board crashes on every flash write (OTA, config save).
  Each build is checked in the ELF before release.
- The ESP32's I2S ADC delivers samples **swapped in pairs**. The fix is in `s_conv_done_cb`.
  It was found by recording the RX audio to WAV and running Direwolf's `atest` on it.

**APRS.**

- Mic-E beacon, SmartBeacon or fixed interval.
- New-N digipeater: fill-in, max WIDEn-N, trap, loop protection, 30 s duplicate filter, DCD.
- Messages with ACK and reply-ack.
- APRS-IS client with a range filter that follows the GPS position. The IGate is off by default.
- One callsign for the whole station.

**Clock.** NTP when a network is available. GPS time is used only with a fresh fix, because
the ATGM336H can repeat a frozen time in its NMEA output; this gave a clock error of −23 s.

**Bluetooth LE.**

- KISS according to the
  [KISS-over-BLE spec](https://github.com/hessu/aprs-specs/blob/master/AX25-KISS-BLE.md), the same
  protocol as Mobilinkd TNC3/TNC4.
- Runs on NimBLE, with the host memory in PSRAM.
- One-way by default: the app shows what the tracker hears and sends, and cannot transmit.
- Tested with APRS Mobile (iOS).
- Classic SPP for APRSdroid needs a separate build (`esp32-devkitc-ve-bt`), because the two
  Bluetooth stacks cannot coexist.
- 2.49 fixed an upstream bug: heard packets went to the app as empty KISS frames
  (`kiss_wrapper(pkg)` read a buffer that nothing filled).

**Web interface.**

- New mobile-first UI in `src/ui_fork.cpp`: Heard (with age), an offline radar map, Packets
  (RX + TX, last 60 min), Messages, and the settings pages.
- Live updates over WebSocket and SSE.
- Hardened after crashes with several clients:
  - a lock around the server's shared client list,
  - at most 2 devices per IP (a busy page for the rest),
  - TCP keepalive against sleeping clients.

**Radio diagnostics in the browser.**

- Audio level in dBV for each packet.
- Test tones (1200/2200 Hz) with PTT.
- HDLC flag and CRC counters.
- RX recorder: a 6 s ring buffer in PSRAM that freezes after a frame, downloadable as WAV.

**Update from GitHub.**

- The tracker reads a manifest (version, size, md5) from branch `fw-ota`.
- TLS is checked against root certificates embedded in flash, because mbedTLS allocations
  had to be moved to PSRAM.
- 8 MB layout with 2 × 3 MB OTA slots.

**Run-time diagnostics.**

- `/diag` shows heap, the smallest free block, task stacks, TCP state, GPS age, the clock
  source and the last core dump.
- Log lines can be uploaded as JSON to a GitHub repository.
- Crashes are decoded with `addr2line` against the ELF kept for each version.

**Removed for size** (`FORK_SLIM`): PPPoS, sensors, WX, telemetry, VPN and the RF-module pages.

## Builds

| PlatformIO env | Bluetooth | Flash layout | Use |
|---|---|---|---|
| `esp32-devkitc-ve-ble-v2` | BLE (KISS) | 8 MB, 2 × 3 MB OTA | **main build**, iOS apps |
| `esp32-devkitc-ve-ble` | BLE | 8 MB | 1.x line (older) |
| `esp32-devkitc-ve-bt` | classic SPP | 8 MB | APRSdroid (Android) |
| `esp32-nodisp` | none | 4 MB | upstream layout, OTA from original firmware |

Ready-made binaries are on branch [`fw-ota`](https://github.com/tobbjo71/ESP32APRS_Audio/tree/fw-ota):

- `*_usb_0x0.bin`: the whole image, flashed at **0x0** over USB. Use it the first time, because
  the partition table differs from upstream.
- `*_ota.bin`: for later updates, via **About → Update from GitHub** or file upload in the web UI.

## Getting started

1. Flash `*_usb_0x0.bin` at 0x0, for example with Espressif's Flash Download Tool or
   `esptool.py write_flash 0x0 file.bin`.
2. Connect to the tracker's own Wi-Fi access point and open http://192.168.4.1.
3. **Before you transmit, set your own callsign and position on the Tracker page.**
   The compiled-in defaults (see `include/config.h`) are the author's.
4. Change the web and AP passwords. The built-in defaults are public in `include/config.h`.
5. Choose the radio's DATA band. Set the RX level with RV2: watch the level meter under
   **More → Radio setup**. Then set the TX level with RV1.

## Building from source

```
git clone -b v2-psram https://github.com/tobbjo71/ESP32APRS_Audio
cd ESP32APRS_Audio
pio run -e esp32-devkitc-ve-ble-v2
```

- The first build compiles ESP-IDF, which takes roughly 10 minutes.
- Your own default Wi-Fi and login values go in `include/local_secrets.h`. The file is
  gitignored, and `config.h` picks it up if it exists.
- Version: `FORK_VERSION` in `include/config.h`. Each released number is one build.

## Credits and licence

- Firmware: Somkiat Nakhonthai (HS5TQA) and contributors – ESP32APRS_Audio. Modem code
  after [vp-digi](https://github.com/sq8vps/vp-digi) by SQ8VPS.
- Fork, board and changes: Tobias, SM0TGY.
- Licence: **GPLv3** (see [LICENSE](LICENSE)). Author headers in the source files are kept.

73 de SM0TGY
