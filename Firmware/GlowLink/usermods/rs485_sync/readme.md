# RS-485 state sync (WLED v16.0.1 usermod)

This usermod keeps WLED controllers in step over an RS-485 cable. A board that is on the network sends its state over the cable. Boards that are offline apply that state: power, brightness, colors, effect, speed, intensity, palette and per-segment settings. Effects stay in phase because the effect timebase is sent too. It is the wired counterpart of WLED's own ESP-NOW sync, and it uses the same rule: online boards send, offline boards receive.

Written for GlowLink (Universal RGB LED Controller), which uses a MAX3485 half-duplex transceiver on GPIO16 (RO), GPIO17 (DI) and GPIO4 (DE and /RE). Licence: EUPL-1.2, like WLED.

## Build

The usermod lives in `Firmware/GlowLink/usermods/rs485_sync` and is enabled by name in `platformio_override.ini`:

```ini
custom_usermods =
  audioreactive_urgb
  rs485_sync
```

## Settings (Config → Usermods → RS485Sync)

| Setting | Default | Meaning |
|---|---|---|
| `role` | Auto | **Auto**: send while connected to Wi-Fi, receive while offline. Also available: **Send only**, **Receive only**, **Send and receive** |
| `baud` | 460800 | Must be the same on every board on the bus |
| `rxPin` / `txPin` / `dePin` | 16 / 17 / 4 | UART1 RX, TX and transceiver direction (high = transmit) |
| `resyncMs` | 2000 | Full-state repeat interval, so a board connected later catches up. 0 turns it off |

## Wire format

```
0xA5 0x5A | type | source id (2, LE) | sequence | length (2, LE) | payload | CRC-16 (2, LE)
```

- **CRC:** CRC-16/CCITT-FALSE, calculated over `type .. payload`.
- **Type 0x01:** the payload is WLED state JSON from `serializeState(forPreset = true, segmentBounds = false)`, plus `"tb"`.
  - No preset IDs and no segment bounds are sent. Each board keeps its own LED counts and segment layout. Segments are matched by ID.
  - The sync word, length and CRC also filter out noise bytes that an idle bus can pick up.
- **Coalescing:** bursts of changes, such as slider drags, are merged into at most one frame every 40 ms.
- **Collision avoidance:** a board sends only after the bus has been quiet for 3–10 ms. The delay is fixed per board and derived from its MAC address.

## Status

`/json/info` contains `"rs485"` with the role and frame counters: `tx`, `rx`, `applied`, `crc`, `json`, `ovf`. The Info page shows a short summary of the same data.

Bench result, 2026-11-30, two rev-1 boards about 1 m apart: 16 of 16 test changes were copied, both in forced receive-only mode and with the receiver really offline in Auto mode. 88 frames were sent with 0 CRC errors.
