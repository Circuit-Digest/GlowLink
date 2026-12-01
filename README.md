# GlowLink: Universal LED Controller

GlowLink is an open-hardware LED controller from [CircuitDigest](https://circuitdigest.com). It is built on the ESP32-S3 and drives two kinds of strips from one board:

- an **addressable** strip (WS2812B, WS2811, SK6812 and similar);
- an **analog** RGB or RGBW strip.

Several boards can share one lighting setup over a wired **RS-485** link. The board on Wi-Fi controls the rest, even where there is no Wi-Fi. An on-board MEMS microphone makes the lights react to sound, and Google Home or Alexa can control them by voice.

The firmware is built on [WLED](https://github.com/wled/WLED) v16.0.1. WLED's source, the board configuration, four GlowLink modules (usermods) and the web dashboard all live in one firmware folder, so the dashboard is all you need to use.

<!-- TODO: link the CircuitDigest build article and add board photos -->

## Features

- **Two LED outputs**
  - **Addressable:** data on GPIO5 through a 5 V level shifter (SN74AHCT1G125).
  - **Analog RGBW:** four low-side N-channel MOSFETs (CSD17318Q2), PWM on GPIO35/37/39/41.
- **RS-485 board-to-board sync.** A MAX3485 half-duplex transceiver. The board on Wi-Fi transmits its light state, and boards on the bus copy it, including effects kept in phase. Any board can transmit or receive.
- **Sound-reactive effects** from an I2S MEMS microphone:
  - ICS-43434 at 3.3 V; or
  - TDK T5848 at 1.8 V, behind an SN74AVC4T774 level translator.
- **Voice control** with Google Home and Amazon Alexa, through the [Sinric Pro](https://sinric.pro) cloud bridge. You can set power, brightness, color, color temperature and named effects.
- **Web dashboard**, served at the board's address:
  - **Tabs:** Lights (color wheel, effects), Presets, Sound, and Settings.
  - **Settings:** Wi-Fi, access point, LED outputs, RS-485 link, voice, firmware update.
  - **First-time setup:** done from the board's own access point.
- **Effects matched to the output.** The analog strip only offers effects made for a single light, such as Breathe, Candle and Strobe. Strip effects such as Chase run on the addressable output only.

## Repository layout

```
GlowLink/
├── Hardware/                  # Manufacturing files
│   ├── Schematic/             # GlowLink.pdf
│   ├── Gerber/                # Gerber and drill files, 2-layer board
│   └── BOM/                   # BOM as CSV, Excel and interactive HTML
│
├── Firmware/                  # Everything that runs on the board
│   └── GlowLink/              # The complete firmware: one PlatformIO project
│       ├── platformio_override.ini   # board pins, LED types, build environments
│       ├── build.sh                  # build and flash script
│       ├── dashboard/                # dashboard source (HTML, CSS, JS, fonts, logo)
│       ├── usermods/                 # GlowLink modules (plus the ones that come with WLED)
│       │   ├── rs485_sync/           # wired state sync between boards
│       │   ├── audioreactive_urgb/   # sound processing with the I2S clock fix
│       │   ├── urgb_dashboard/       # serves the dashboard, output layout, effect guard
│       │   └── sinric_voice/         # Google Home / Alexa through Sinric Pro
│       └── wled00/, platformio.ini, …  # WLED v16.0.1 core, included as source
│
├── Docs/
│   ├── Architecture.md        # hardware blocks, firmware structure, data flows, memory
│   └── User_Guide.md          # first setup, dashboard, multi-board links, troubleshooting
│
├── LICENSE                    # EUPL-1.2, for the hardware and the firmware
└── README.md
```

## Hardware at a glance

| Block | Part |
|---|---|
| MCU | ESP32-S3-MINI-1-N4R2 (Wi-Fi, Bluetooth LE) |
| Power | TPS54302 step-down converter, LT1117-3.3 (3.3 V), AP2112K-1.8 (1.8 V for the T5848) |
| Addressable output | SN74AHCT1G125 5 V buffer (level shifter) |
| Analog output | 4 × CSD17318Q2 MOSFETs (R, G, B, W) |
| RS-485 | MAX3485, 120 Ω termination, 1 kΩ bias resistors |
| Microphones | ICS-43434 (M1), TDK T5848 (M2), SN74AVC4T774 level translator |
| Connectors | USB-C, 3.5 mm pitch terminal blocks (2 × 3-pin, 1 × 7-pin) |

The demo boards were tested with a 12 V supply. Check the schematic before using a different supply voltage. Details are in [`Hardware/README.md`](Hardware/README.md) and [`Docs/Architecture.md`](Docs/Architecture.md).

## Getting started

1. **Make the board.** Order the PCB from [`Hardware/Gerber`](Hardware/Gerber) and source the parts from the [BOM](Hardware/BOM). Fit one microphone, M1 or M2; see [`Hardware/README.md`](Hardware/README.md#assembly-notes).
2. **Flash the firmware.**
   Download the `*_factory.bin` for your board from [Releases](https://github.com/Circuit-Digest/GlowLink/releases) and write it at address 0 with esptool (Python 3 needed):

   ```bash
   pip install esptool
   python -m esptool --chip esp32s3 --port COM5 write_flash 0x0 GlowLink_<version>_urgb_n4r2_m2_factory.bin
   ```

   Use your board's serial port: `COM5` on Windows, `/dev/ttyACM0` on Linux, `/dev/cu.usbmodem…` on macOS.

   To build from source instead:

   ```bash
   git clone https://github.com/Circuit-Digest/GlowLink.git
   cd GlowLink
   bash Firmware/GlowLink/build.sh urgb_n4r2_m2 upload COM5    # pick your build and serial port
   ```

   Which build to choose, and the prerequisites, are in [`Firmware/README.md`](Firmware/README.md).
3. **Connect it to Wi-Fi:**
   1. Join the board's access point `GlowLink-xxxxxx` (password `12345678`).
   2. Open `http://4.3.2.1`.
   3. Under **Settings › Wi-Fi**, pick your network and choose **Connect**.
   4. The page shows the board's new address. Choose **Done**, and switch your device back to your network.
4. **Describe your strips** under **Settings › LED outputs**: pixel count, LED type, color order, RGB or RGBW.

Day-to-day use, connecting several boards and voice setup are covered in the [User Guide](Docs/User_Guide.md).

## Licence

Copyright (c) 2026 Dharagesh and Circuit Digest. The hardware design files and the firmware are licensed under the [European Union Public Licence v1.2 (EUPL-1.2)](LICENSE).

Third-party components:

- **WLED v16.0.1** (the WLED source in `Firmware/GlowLink/`): © Christian Schwinne and the WLED contributors, EUPL-1.2. See [`Firmware/GlowLink/LICENSE`](Firmware/GlowLink/LICENSE). GlowLink's own files there are:
  - `platformio_override.ini` and `build.sh`;
  - `dashboard/`;
  - `usermods/rs485_sync`, `audioreactive_urgb`, `urgb_dashboard` and `sinric_voice`.

  `audioreactive_urgb` is a modified copy of WLED's `audioreactive` usermod.
- **Lato font** in the dashboard: © 2010-2014 tyPoland Lukasz Dziedzic, SIL Open Font License 1.1 ([`OFL-Lato.txt`](Firmware/GlowLink/dashboard/assets/OFL-Lato.txt)).
- **CircuitDigest logo** (`Firmware/GlowLink/dashboard/assets/logo.webp`): a trademark of Semicon Media Pvt. Ltd., not covered by the licence above. If you distribute a modified version, replace the logo.

## Credits

- Firmware based on [WLED](https://github.com/wled/WLED) by Christian Schwinne and the WLED contributors.
- Voice protocol following the [Sinric Pro SDK](https://github.com/sinricpro/esp8266-esp32-sdk). The SDK itself is not used; the module is an independent implementation.
