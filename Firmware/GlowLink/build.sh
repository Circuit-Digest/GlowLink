#!/usr/bin/env bash
# build.sh
# Builds and flashes the GlowLink firmware
#
# GlowLink: Universal LED Controller
#
# Copyright (c) 2026 Dharagesh and Circuit Digest
# https://github.com/Circuit-Digest/GlowLink
# Licensed under the European Union Public Licence v1.2 (EUPL-1.2)
#
#    ██████╗ ██╗      ██████╗ ██╗    ██╗██╗     ██╗███╗   ██╗██╗  ██╗
#   ██╔════╝ ██║     ██╔═══██╗██║    ██║██║     ██║████╗  ██║██║ ██╔╝
#   ██║  ███╗██║     ██║   ██║██║ █╗ ██║██║     ██║██╔██╗ ██║█████╔╝
#   ██║   ██║██║     ██║   ██║██║███╗██║██║     ██║██║╚██╗██║██╔═██╗
#   ╚██████╔╝███████╗╚██████╔╝╚███╔███╔╝███████╗██║██║ ╚████║██║  ██╗
#    ╚═════╝ ╚══════╝ ╚═════╝  ╚══╝╚══╝ ╚══════╝╚═╝╚═╝  ╚═══╝╚═╝  ╚═╝
#
# Build GlowLink (Universal LED Controller) firmware: WLED v16.0.1 + GlowLink usermods, one PlatformIO project.
# Usage: Firmware/GlowLink/build.sh [env ...]                (default: urgb_n8_m2)
#        Firmware/GlowLink/build.sh urgb_n8_m2 upload COM5   (build + flash one board; Linux: /dev/ttyACM0)
set -euo pipefail
cd "$(dirname "$0")"

[ -d node_modules ] || npm ci --no-audit --no-fund
npm run build >/dev/null   # regenerates WLED's web UI headers wled00/html_*.h (generated, never edit)

if [ "${2:-}" = "upload" ]; then
  python -m platformio run -e "$1" -t upload --upload-port "$3"
else
  envs=("${@:-urgb_n8_m2}")
  args=()
  for e in "${envs[@]}"; do args+=(-e "$e"); done
  python -m platformio run "${args[@]}"
fi
