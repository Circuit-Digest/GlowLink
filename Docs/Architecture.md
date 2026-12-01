# GlowLink architecture

This document explains how the hardware blocks, the WLED core and the GlowLink modules fit together. For build steps see [`Firmware/README.md`](../Firmware/README.md); for everyday use see the [User Guide](User_Guide.md).

## Hardware blocks

```
                     ┌──────────────────────────────┐
  I2S mic ──────────►│ GPIO12 SCK  GPIO14 WS        │
  (ICS-43434 3.3 V   │ GPIO15 SD                    │
   or T5848 1.8 V    │                              │ GPIO5 ──► SN74AHCT1G125 ──► addressable strip (DATA)
   via SN74AVC4T774) │      ESP32-S3-MINI-1         │
                     │                              │ GPIO35/37/39/41 ──► 4 × CSD17318Q2 (low side) ──► analog R G B W
  RS-485 bus ◄──────►│ GPIO16 RO  GPIO17 DI         │
  (MAX3485)          │ GPIO4  DE+/RE                │ GPIO6 ──► status LED (blue)
                     │                              │ GPIO0 ◄── BOOT button
                     └──────────────────────────────┘
  Power: TPS54302 step-down converter, LT1117-3.3 and AP2112K-1.8 regulators (see the schematic for the full power path)
```

| Block | Notes |
|---|---|
| Addressable output | GPIO5 drives an SN74AHCT1G125 at 5 V, so 3.3 V logic meets the 5 V input threshold of WS281x/SK6812 pixels. WLED drives it through the ESP32-S3 RMT peripheral. |
| Analog output | Four N-channel MOSFETs switch the strip's R, G, B and W cathodes to ground. The gates are driven straight from the GPIOs (22 Ω series, 100 kΩ pull-down). WLED drives them with LEDC PWM at about 9.8 kHz. |
| Microphones | Both send 24-bit samples in 32-bit I2S slots. M1 (ICS-43434) answers in the right slot, M2 (T5848) in the left slot. M2 sits behind the SN74AVC4T774 translator because it runs at 1.8 V. |
| RS-485 | MAX3485, half duplex. GPIO4 is high only while transmitting, and R21 holds it low (receive) during reset. A 120 Ω terminator and 1 kΩ bias resistors are fitted. |

## Firmware structure

```
┌─────────────────────────────────────────────────────────────────────┐
│ GlowLink dashboard (HTML/CSS/JS, gzipped into flash, served at /)   │
├─────────────────────────────────────────────────────────────────────┤
│ GlowLink usermods                                                    │
│  rs485_sync │ audioreactive_urgb │ urgb_dashboard │ sinric_voice     │
├─────────────────────────────────────────────────────────────────────┤
│ WLED v16.0.1 core: effects engine, segments, presets, JSON API,     │
│ WebSocket, Wi-Fi / access point, OTA update, settings storage       │
├─────────────────────────────────────────────────────────────────────┤
│ ESP-IDF 4.4.8 / Arduino-ESP32 2.0.18 (Tasmota platform)             │
└─────────────────────────────────────────────────────────────────────┘
```

- **One firmware tree.** `Firmware/GlowLink/` holds WLED's source next to GlowLink's files. Two changes from upstream: one `.gitignore` line, and WLED's contributor guides are left out. All board-specific choices are in `platformio_override.ini`: pins, LED types, default pixel counts, microphone pins and branding. WLED's `platformio.ini` loads it through `extra_configs`.
- **Usermods are WLED's plug-in mechanism.** They hook into setup, the main loop, state changes, the info and config JSON, and the web server. Each one lives in its own folder under `usermods/` and is listed by name under `custom_usermods` in the build environments.

| Usermod | Role |
|---|---|
| [`rs485_sync`](../Firmware/GlowLink/usermods/rs485_sync/readme.md) | Sends the board's state (WLED state JSON plus the effect timebase) as CRC-checked frames on the bus, and applies frames from other boards. The readme has the full wire format. |
| `audioreactive_urgb` | WLED's audio processing (FFT, volume and frequency data for sound effects). It samples I2S at 44.1 kHz and decimates 2:1 to the 22,050 Hz WLED expects, which keeps both microphones' bit clocks in spec. |
| [`urgb_dashboard`](../Firmware/GlowLink/usermods/urgb_dashboard/readme.md) | Serves the dashboard and its assets, and renames boards to "GlowLink XXXX". At boot it moves an analog output that overlaps another output, and it switches any output running an effect that doesn't fit its LED type to Solid. |
| [`sinric_voice`](../Firmware/GlowLink/usermods/sinric_voice/readme.md) | A Sinric Pro device client. It runs its own WebSocket client over AsyncTCP and signs every message with HMAC-SHA256. |

## Data flows

**Dashboard.** The browser loads `/` from the board and then talks only to WLED's JSON API:

| Endpoint | Used for |
|---|---|
| `/json` | Load state, info, effects and palettes |
| `/json/fxdata` | Effect metadata: sliders, and which LED types an effect suits |
| `/json/state` (POST) | Change the lights |
| `/json/cfg` | Settings (POST to change) |
| `/json/net` | Wi-Fi scan |
| `/update` | Firmware upload |
| `/ws` | Live updates pushed from the board |
| `/json/nodes` | Discover other boards on the network |

One dashboard can switch between several boards.

**Voice:**

```
"Hey Google, ..."  ──►  Google Home / Alexa  ──►  Sinric Pro cloud  ──ws://ws.sinric.pro──►  sinric_voice
                                                                                              │
                                                       WLED state change  ◄───────────────────┘
```

Only the board on Wi-Fi connects to Sinric Pro. Changes made on the board, such as power or brightness from the dashboard, are sent back as events, so the voice apps stay in step.

**RS-485 relay.** Every state change on the transmitting board, whatever its source (dashboard, voice, preset, button), becomes a frame on the bus. Rules:

- **Rate:** changes are sent at most every 40 ms.
- **Resync:** the full state repeats every 2 s, so a board connected later catches up.
- **Matching:** receiving boards match segments by ID and keep their own LED counts.
- **Auto role:** a board transmits while it is on Wi-Fi and receives while it is offline.

**Audio:**

```
mic ──I2S 44.1 kHz──► half-band FIR, decimate 2:1 ──► 22,050 Hz ──► WLED FFT / AGC ──► sound-reactive effects
```

## Effects and LED types

WLED marks each effect with flags in its metadata:

| Flag | Suits |
|---|---|
| `0` | A single light, like the analog output |
| `1` | A 1D strip |
| `2` | A 2D matrix |
| (none) | A 1D strip only |

GlowLink applies this in three places:

- **Dashboard:** each output lists only effects that fit it (23 for the analog output, 163 for a pixel strip on v16.0.1).
- **Voice:** an effect is applied only to outputs that fit it.
- **`urgb_dashboard`:** it checks every 250 ms and switches a mismatched output to Solid. This catches effects set from WLED's own UI or from presets.

Choosing an effect also loads its defaults. If the effect has no palette of its own, the palette is set to "Default", so the effect draws in the selected color.

## Settings storage

| Data | Where |
|---|---|
| LED outputs, Wi-Fi network name, access point, usermod settings | `cfg.json` on the board's LittleFS |
| Wi-Fi passwords | `wsec.json` (never served over HTTP) |
| Presets | `presets.json` |
| Sinric Pro app key and secret | ESP32 NVS (not in `cfg.json`, which WLED serves on the LAN) |

A factory reset (BOOT held for more than 10 s) formats LittleFS. The Sinric keys stay in NVS until **Forget keys** is used.

## Flash and memory

Measured on the v16.0.1 builds:

| Build | App partition used | Static RAM |
|---|---|---|
| `urgb_n8_m2` / `urgb_n8_m1` (N8, 8 MB flash) | 1.33 MB of 2 MB (64 %) | 25 % |
| `urgb_n4r2_m2` (N4R2, 4 MB flash, PSRAM) | 1.33 MB of 1.5 MB (85 %) | 15 % |

Free heap at run time on an N8 board with both outputs, the microphone, RS-485 and voice active is about 150 KB.
