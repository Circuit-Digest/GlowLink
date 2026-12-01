# GlowLink firmware

`Firmware/GlowLink/` is the complete firmware in one PlatformIO project. It contains:

- **WLED v16.0.1:** the upstream source, so you get the effects engine, JSON API, Wi-Fi and OTA updates. Two changes from upstream:
  - one line in `.gitignore`, so our board configuration is tracked;
  - WLED's contributor and AI-agent guides (`AGENTS.md`, `CONTRIBUTING.md`, `docs/`, `.github/*instructions.md`) are left out.
- **Board configuration:** `platformio_override.ini` sets the pins, LED types, microphone, branding and build environments. WLED's `platformio.ini` loads it automatically.
- **GlowLink usermods** (add-on modules) in `usermods/`, next to the ones that come with WLED.
- **The GlowLink dashboard** in `dashboard/`, served by the board as its home page.

Licence: [EUPL-1.2](../LICENSE), like WLED. WLED's own copyright notice and licence are in `GlowLink/LICENSE`.

## Prerequisites

- Bash (Git Bash on Windows).
- Python 3 with PlatformIO 6.1.17: `pip install -r Firmware/GlowLink/requirements.txt`. The build script calls `python -m platformio`, so `pio` doesn't have to be on PATH.
- Node.js 20 or newer. WLED builds its own web UI before PlatformIO runs.
- **Windows:** keep the clone path short, for example `C:\GlowLink` or `D:\Projects\GlowLink`. Some library files sit about 145 characters deep inside the project, and the compiler can't open paths longer than 260 characters. If the clone path is too long, the build stops with "No such file or directory" for a file that exists.

## Flash a release

Ready-made images are on the [Releases](https://github.com/Circuit-Digest/GlowLink/releases) page:

- **`*_factory.bin`:** the complete image for a new board (bootloader, partition table and firmware), written at address 0:

  ```bash
  pip install esptool
  python -m esptool --chip esp32s3 --port COM5 write_flash 0x0 GlowLink_<version>_urgb_n8_m2_factory.bin
  ```

- **`GlowLink_<version>_<build>.bin`:** the firmware alone, for **Settings › Board › Update firmware**.

## Build and flash

```bash
bash Firmware/GlowLink/build.sh                              # build urgb_n8_m2 (default)
bash Firmware/GlowLink/build.sh urgb_n8_m2 urgb_n4r2_m2      # several builds
bash Firmware/GlowLink/build.sh urgb_n4r2_m2 upload COM5     # build and flash (Linux: /dev/ttyACM0)
```

The firmware image ends up in `Firmware/GlowLink/.pio/build/<build>/firmware.bin`.

Choose the build that matches the module and the microphone fitted on your board:

| Build | Module | Microphone |
|---|---|---|
| `urgb_n4r2_m2` | ESP32-S3-MINI-1-N4R2 (as in the BOM: 4 MB flash, 2 MB PSRAM) | M2 T5848, left I2S slot |
| `urgb_n8_m2` | ESP32-S3-MINI-1-N8 (8 MB flash, no PSRAM) | M2 T5848, left I2S slot |
| `urgb_n8_m1` | ESP32-S3-MINI-1-N8 | M1 ICS-43434, right I2S slot |

The `*_miclog` variants also print the microphone level to the serial port every 20 ms.

- **Flashing:** goes over the USB-C port (native USB). If no serial port appears, hold BOOT (SW2), tap EN (SW1) and release BOOT.
- **Updates:** once the board runs GlowLink, later updates can go through **Settings › Board › Update firmware** in the dashboard.

## First start

1. **Connect to the access point.** The board opens `GlowLink-xxxxxx`, with password `12345678`; join it and open `http://4.3.2.1`.
2. **Set up Wi-Fi.** Under **Settings › Wi-Fi**, pick your network and choose **Connect**. The board joins without restarting and keeps its access point open until the page has shown its new address; **Done** closes it. The board is then reachable at that address or at `http://glowlink-xxxxxx.local`.
3. **Describe your strips.** Under **Settings › LED outputs**:
   1. Set the pixel count, LED type and color order of the addressable strip.
   2. Choose RGB or RGBW for the analog strip.
   3. Choose **Save and restart**.

On the very first start, the board restarts once by itself. WLED places every default output at LED 0, so GlowLink moves the analog output behind the pixels.

## GlowLink usermods

| Usermod | What it does |
|---|---|
| [`rs485_sync`](GlowLink/usermods/rs485_sync/readme.md) | Wired state sync between boards over the MAX3485. The board on Wi-Fi transmits its light state, and boards on the bus copy it. Messages are framed and CRC-checked. |
| [`audioreactive_urgb`](GlowLink/usermods/audioreactive_urgb/) | A copy of WLED's `audioreactive` usermod with an I2S clock fix (see below). It keeps the same usermod ID, so all sound-reactive effects work unchanged. |
| [`urgb_dashboard`](GlowLink/usermods/urgb_dashboard/readme.md) | Serves the dashboard and names boards "GlowLink XXXX". It also keeps the outputs from overlapping, and keeps each output on effects made for its LED type. |
| [`sinric_voice`](GlowLink/usermods/sinric_voice/readme.md) | Google Home and Alexa control through Sinric Pro: power, brightness, color, color temperature and named effects. |

### I2S clock fix (`audioreactive_urgb`)

WLED samples audio at 22,050 Hz, so the I2S bit clock is 1.4112 MHz.

| Microphone | Bit-clock rule | At 1.4112 MHz |
|---|---|---|
| T5848 | Must run at 0.6–0.8 MHz or 2.0–3.7 MHz | Falls in the gap |
| ICS-43434 | Needs at least 23 kHz sampling | Too slow |

With `-D AR_I2S_OVERSAMPLE=2` (set for all GlowLink builds), the module samples at 44.1 kHz, which gives a 2.8224 MHz bit clock. A 61-tap half-band FIR filter then decimates back to 22,050 Hz, so WLED's FFT and effects see the rate they expect.

## Pin map

| GPIO | Function |
|---|---|
| 5 | Addressable LED data (through the SN74AHCT1G125 5 V buffer) |
| 35 / 37 / 39 / 41 | Analog R / G / B / W (low-side MOSFETs) |
| 12 / 14 / 15 | I2S SCK / WS / SD |
| 13 | T5848 WAKE (unused by the firmware) |
| 16 / 17 / 4 | RS-485 RO / DI / DE+RE |
| 6 | Status LED (blue, active high) |
| 0 | BOOT button |
