# Voice control via Sinric Pro (WLED v16.0.1 usermod)

This usermod puts GlowLink (Universal RGB LED Controller) into **Google Home** and **Amazon Alexa** as a smart light, so commands like "Hey Google, turn the stage lights blue" or "Alexa, set the stage lights to 40 percent" work. It talks to the [Sinric Pro](https://sinric.pro) cloud bridge, which is free for up to 3 devices.

Only the board connected to Wi-Fi talks to the cloud. Each command is applied as a normal WLED state change, so the `rs485_sync` usermod passes it to the boards on the RS-485 cable.

Licence: EUPL-1.2, like WLED.

## Setup

1. Create a free account at sinric.pro.
2. Add a device of type **Smart Light Bulb**. Its name is the name you say. Copy its **Device ID** (24 characters).
3. Under **Credentials**, copy the **App Key** (36 characters) and **App Secret** (73 characters).
4. On the board's dashboard, open the **Voice** tab (`http://<board>/dashboard#voice`), paste the three values and choose **Save and connect**. For effects, also add an effects device (see below). When the status shows "Connected to Sinric Pro", the board is ready.
5. Connect your voice assistant:
   - **Google Home app:** + > Works with Google > Sinric Pro > sign in.
   - **Alexa app:** enable the Sinric Pro skill.

| Voice command | WLED action |
|---|---|
| Power on/off (`setPowerState`) | `on` |
| Brightness, set or adjust (`setBrightness`, `adjustBrightness`) | master brightness |
| Color (`setColor`) | that color on every segment. An effect that draws with colors (Breathe, Chase, Gravimeter, …) keeps running, with the palette set to Default so the color shows. Any other effect (Rainbow, Fire 2012, …) changes to Solid. |
| Color temperature (`setColorTemperature`, increase/decrease) | white point converted to RGB (`colorKtoRGB`); 2200, 2700, 4000, 5500 and 7000 K steps |
| Mode (`setMode`), effects device | the WLED effect or saved preset with that name, on the outputs that can show it |

Changes made locally (dashboard, WLED app, RS-485) are reported back to Sinric Pro as events, so the Google Home and Alexa apps show the right power and brightness. Events are limited to one per second.

## Effects by voice (optional second device)

A Smart Light Bulb has no effect control. On the free plan, a Sinric Pro device template holds only 3 capabilities (one per device licence), so one template cannot carry power, brightness, color, color temperature and a mode. The board therefore accepts a second device ID, the **effects device**, which drives the same lights.

1. In Sinric Pro, open **Device Templates** and add a template with **Power** and **Mode**.
2. Configure the mode: name it **Pattern** and add values that match effect or preset names on the board, for example Solid, Rainbow, Fire 2012, Twinkle, Gravimeter.
3. Add a device from the template, for example "Stage effects". Paste its Device ID as **Effects device ID** on the Voice tab and save.
4. Sync the assistant, then say "Hey Google, set stage effects pattern to rainbow" or "Alexa, set stage effects pattern to fire 2012".

How mode values are matched:
- Spaces and capitals are ignored, so "fire 2012" finds "Fire 2012".
- Effects are searched first, then saved presets 1 to 100.
- A sound-reactive effect (`v` or `f` in its flags) also switches the microphone on.
- **Output type is respected.** A one-light segment (the analog RGBW output) only gets effects whose flags contain `0`, which is WLED's mark for PWM and on/off lights (23 effects on v16.0.1, e.g. Breathe, Colorloop, Candle, Strobe). A pixel strip gets effects marked `1`; empty flags mean 1D only, as in WLED's own UI.
  - "Chase" changes the pixel strip and leaves the analog output as it was; the log line ends in `(pixel strip only)`.
  - If no output can show the effect, the command fails with "<effect> needs a pixel strip".
- **Effect defaults are loaded** (`fxdef`): the effect's own speed and intensity. The palette is the effect's own (Fire 2012 → Fire), otherwise **Default**, which draws in the color you set. A palette left over from an earlier effect would otherwise hide your color, e.g. Breathe glowing green from "Aurora 2".

The Mode capability maps to Alexa's ModeController and Google Home's Modes trait (Sinric Pro help, "Mode Capability").

The two devices use one connection. Power on the effects device switches the lights like the bulb, and both devices receive power events, so the apps stay in step.

The board does not send mode events. After a local effect change, the apps keep showing the last pattern set by voice.

## How it is built

- **Own protocol implementation.** This is an independent implementation of the Sinric Pro device protocol (payloadVersion 2, signatureVersion 1), following the official SDK (https://github.com/sinricpro/esp8266-esp32-sdk). The SDK itself is not used: it needs ArduinoJson 7 (WLED bundles 6) and is licensed CC-BY-SA.
- **Own WebSocket client.** A small RFC 6455 client runs over AsyncTCP, which is already part of WLED. It checks the server's `Sec-WebSocket-Accept`, masks every frame it sends, and pings every 60 s.
- **Signed messages.** Every message carries `base64(HMAC-SHA256(payload text, app secret))`. Requests with a bad signature are rejected.
- **Credentials.** The app key and secret are stored in **NVS**, never in `cfg.json`, because WLED serves that file on the LAN. The settings page shows only whether they are stored. **Forget keys** on the Voice tab erases them.

## Security limitation

The connection is **not encrypted**: it uses `ws://ws.sinric.pro:80`, the SDK's `SINRICPRO_NOSSL` mode. WLED 16's ESP32-S3 framework (Tasmota Arduino 2.0.18) is built with `CONFIG_MBEDTLS_TLS_DISABLED`, so `wss://` cannot be linked on this base.

- **What still holds:** commands cannot be forged, and the app secret never leaves the board.
- **What is exposed:** the app key and the commands themselves can be read on the network path.

On a TLS-capable base, such as WLED 17 on ESP-IDF 5, switch the client to `wss://` and verify the server against ISRG Root X1.

## Status

`/json/info` contains `"sinric"`:

| Field | Meaning |
|---|---|
| `state` | Connection state |
| `socket` | WebSocket is open |
| `connected` | The server sent its timestamp, i.e. the app key was accepted |
| `fxDevice` | An effects device ID is set |
| `rx` | Messages received |
| `requests` | Commands handled |
| `badSig` | Requests rejected for a bad signature |
| `error` | Last error |
| `log` | The last 6 commands, newest first, with the result (`ok` or `failed: <reason>`). Commands from the effects device start with `effects:`. The dashboard shows them as "Recent voice commands". |

Tested with a Sinric Pro account and Google Home: power, brightness, color and effects (through the effects device) by voice.
