# GlowLink hardware (rev 1)

Manufacturing files for the GlowLink Universal LED Controller, licensed under the [EUPL-1.2](../LICENSE).

| Folder | Contents |
|---|---|
| [`Schematic/`](Schematic/) | `GlowLink.pdf`, the full schematic |
| [`Gerber/`](Gerber/) | Gerber (RS-274X) and Excellon drill files, exported from Altium Designer |
| [`BOM/`](BOM/) | Bill of materials: `.csv` and `.xlsx` (value, manufacturer, DigiKey part number and link, datasheet link, quantity; the `.xlsx` has clickable links) and an interactive `.html` BOM (open it in a browser to see where each part sits on the board) |

## Gerber files

The board has **two copper layers**. Most fabs accept the `Gerber/` folder as a zip file.

| File | Layer |
|---|---|
| `Main.GTL` / `Main.GBL` | Top / bottom copper |
| `Main.GTS` / `Main.GBS` | Top / bottom solder mask |
| `Main.GTO` / `Main.GBO` | Top / bottom silkscreen |
| `Main.GTP` / `Main.GBP` | Top / bottom paste (for a stencil) |
| `Main.GM`, `Main.GKO`, `Main.GM1` | Board profile, keep-out and mechanical 1 |
| `Main-RoundHoles.TXT`, `Main-SlotHoles.TXT` | Drill files: plated and non-plated holes and slots; the smallest hole is 0.3 mm |
| `Main.GD1`, `Main.GG1`, `Main.GM13`, `Main.GM15`, `Main.GPT`, `Main.GPB` | Drill drawing and guide, extra mechanical layers, pad masters; for reference only |
| `*.REP`, `*.EXTREP`, `*.DRR`, `*.LDP`, `*.apr`, `*.APR_LIB` | Export reports and apertures |

## Assembly notes

- **Microphones: fit one of the two.** Then use the matching firmware build (`*_m1` or `*_m2`, see [`Firmware/README.md`](../Firmware/README.md)).
  - **M1:** ICS-43434, 3.3 V. Leave out U4.
  - **M2:** T5848, 1.8 V, behind U4. Leave out M1.
- **MCU module:** the BOM lists the ESP32-S3-MINI-1-N4R2. The pin-compatible ESP32-S3-MINI-1-N8 also works, with its own firmware build (see [`Firmware/README.md`](../Firmware/README.md)).
