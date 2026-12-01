# GlowLink user guide

## First setup

1. **Power the board.** On first start it opens its own Wi-Fi access point, **`GlowLink-xxxxxx`** (the last six characters come from the board's MAC address). The password is **`12345678`**.
2. **Open the dashboard.** Join that network with a phone or laptop and open **`http://4.3.2.1`**. A banner says the board is not on Wi-Fi yet.
3. **Set up Wi-Fi.** Choose **Set up Wi-Fi** (or **Settings › Wi-Fi**) and:
   1. Pick your network from the list. The board scanned before you connected, so it shows at once. **Scan again** refreshes it; your device may lose the connection to the board for a few seconds while it scans.
   2. Enter the password.
   3. Choose **Connect**.

   The board joins your network without restarting. Its access point stays open until the page has shown the board's new address.
4. **Finish.** Note the address, choose **Done** (the access point closes), switch your device back to your normal network and open the board at that address or at **`http://glowlink-xxxxxx.local`**. If the board can't join (for example a wrong password), the page says so and the access point stays on for another try.
5. **Describe your strips.** Under **Settings › LED outputs**:
   1. Set the pixel count, LED type and color order of the addressable strip.
   2. Choose RGB or RGBW for the analog strip.
   3. Choose **Save and restart**.

> `.local` names don't resolve on some Android versions. Use the IP address there.

## The dashboard

The top of the page shows:
- **Board name and status:** Wi-Fi signal in dBm, RS-485 state, voice status.
- **Master brightness slider and power button.** Brightness is set only here and applies to both outputs.
- **Board picker (top right).** If you have several boards, switch between them here, or add one by address with **+**.

| Tab | What it does |
|---|---|
| **Lights** | One card per output. Each card has an on/off switch, a color wheel with quick colors and the effect list. For the analog strip in RGBW mode it also has the white-channel level. The effect list only shows effects that suit that output. Effects that use them get palette, speed and intensity controls. |
| **Presets** | Saved looks. Tap one to apply it, or save the current look under a name. |
| **Sound** | Microphone on/off, live input level, gain, noise gate and AGC (automatic gain control), plus the sound-reactive effects. Picking one turns the microphone on. |
| **Settings** | Wi-Fi and access point, LED outputs, RS-485 link, Voice assistants and Board (name, firmware update, restart, details). |

## Connecting several boards (RS-485)

Boards can share one lighting setup over a twisted-pair cable:

1. **Wire the bus.** Connect **A to A**, **B to B** and **GND to GND** on every board; the terminal markings are on the silkscreen and in the schematic. Use twisted pair for A/B.
2. **Leave the roles on Auto** (**Settings › RS-485 link › Role**). The board connected to Wi-Fi transmits, and boards without Wi-Fi follow the bus. Whatever you change on the online board, from the dashboard, by voice or through a preset, appears on the others within a fraction of a second.
3. **Check the link.** The **Link status** panel shows TX and RX frame counts and CRC errors. A healthy link shows no growing CRC count.

Notes:
- **Termination:** each rev-1 board has a 120 Ω terminator fitted. On a bus with more than two boards, only the two boards at the ends of the cable should keep it.
- **Segments:** boards match outputs by segment number and keep their own pixel counts, so boards with different strip lengths can share one setup.

## Voice control

Under **Settings › Voice assistants**:

1. Create a free account at [sinric.pro](https://sinric.pro) and add a **Smart Light Bulb** device. Name it the way you will say it, for example "Stage lights".
2. Copy its Device ID, plus the App Key and App Secret from **Credentials**, into the dashboard. Choose **Save and connect**. The status changes to "Connected to Sinric Pro".
3. In the Google Home app, add **Sinric Pro** under Works with Google. In the Alexa app, enable the Sinric Pro skill.

Things to say:
- "Hey Google, turn on the stage lights."
- "Alexa, set the stage lights to 40 percent."
- "Hey Google, make the stage lights blue."

For effects by voice ("set stage effects pattern to rainbow"), add a second device from a Power + Mode template. **How to set it up** in the dashboard and the [voice module readme](../Firmware/GlowLink/usermods/sinric_voice/readme.md) explain the steps. **Recent commands** shows exactly what the assistant sent.

## Updating the firmware

Under **Settings › Board › Update firmware**, choose the `firmware.bin` built for your board. Building is described in [`Firmware/README.md`](../Firmware/README.md). The board installs the image and restarts in about 15 seconds; your settings are kept.

## Troubleshooting

| Problem | What to try |
|---|---|
| Colors are wrong (red shows as green or blue) | **Settings › LED outputs › Color order**: try the next order, then save. |
| Only part of the strip lights up | Check the pixel count, the strip's power feed and the current limit under **Settings › LED outputs**. |
| An output shows "Dimmed by another app" | Choose **Reset to 100%**. Another app lowered that output's own brightness. |
| The board can't be found on the network | Use its IP address instead of the `.local` name. Make sure your device is on the same network. |
| You changed Wi-Fi and lost the board | Hold the **BOOT** button for 5 to 10 seconds and release it. The access point opens and you can reach the board at `http://4.3.2.1`. |
| You want to start over | Hold **BOOT** for more than 10 seconds: a factory reset erases settings and presets. Afterwards, set up the LED outputs again. |
| No serial port when flashing | Hold **BOOT**, tap **EN** and release **BOOT**, then flash again. |
