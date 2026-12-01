# GlowLink dashboard, board identity and effect guard (WLED v16.0.1 usermod)

This usermod makes a WLED build behave as a GlowLink board. Licence: EUPL-1.2, like WLED.

## What it does

- **Serves the dashboard** at `/` (the board's home page) and at `/dashboard`. The fonts and logo are served under `/dashboard/assets/` and cached for 30 days.
  - **WLED's own UI** stays reachable at `/?wled`.
  - **Hotspot mode:** requests for other host names (captive-portal checks) are left to WLED, which redirects them to `http://4.3.2.1`.
- **Renames boards once, after boot.** Boards that still carry WLED's generic names, or this project's earlier names, are renamed. Names chosen by the user are kept.

  | Name | Old | New |
  |---|---|---|
  | Board name | `WLED` | `GlowLink XXXX` (last 4 MAC digits) |
  | Access point | `WLED-AP` | `GlowLink-xxxxxx` |
  | mDNS | `wled-xxxxxx` | `glowlink-xxxxxx.local` (used after the next restart) |

- **Output layout.** WLED starts every default output at LED 0 (first boot, factory reset), so the analog output would overlap pixel 0 and mirror it. Once per boot, an analog output that overlaps another output is moved behind the others. WLED then rebuilds its outputs, saves the change and restarts once.
- **Effect guard.** Every 250 ms it checks each output's effect against WLED's effect flags (`0` single light, `1` strip, `2` matrix; no flags means strip only). An output running an effect that doesn't fit it is switched to Solid. This catches effects set from WLED's own UI, presets or playlists, which apply an effect to every selected output.

## How the page is built

The dashboard source is in [`Firmware/GlowLink/dashboard/`](../../dashboard/): `index.html`, `style.css`, `app.js` and `assets/`. Before this usermod compiles, the PlatformIO extra script `gen_dashboard.py`:

1. inlines the CSS and JS into the HTML;
2. gzips the result;
3. writes `dashboard_page.h`, together with the logo and fonts as byte arrays.

`dashboard_page.h` is generated, so it is not in git.

To work on the page, open the local `index.html` in a browser and point it at a board on your network: `index.html?host=192.168.1.50#lights`. WLED allows cross-origin requests, so the page can talk to the board directly.
