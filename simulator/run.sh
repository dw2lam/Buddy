#!/bin/bash
# The Tamagotchi gadget's simulator: the real firmware, built for the Mac, in a
# window drawn like the printed case (Waveshare ESP32-S3-Touch-AMOLED-1.75).
#
#   simulator/run.sh                  build if needed, open the window
#   simulator/run.sh --headless ...   no window; commands on stdin (send sim.help)
#   simulator/run.sh --help           every option
#
# It runs from .work/tamagotchi (assembled from base/ + the gadget's patch and
# overlay). That is made if it's missing; otherwise it's used as it is, so
# edits there that aren't saved yet (scripts/save.py) are what you see.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
sim="$root/.work/tamagotchi/esp32/simulator/ws175"
if [ ! -x "$sim/run.sh" ]; then
  echo "Assembling .work/tamagotchi..." >&2
  "$root/scripts/assemble.sh" tamagotchi
fi
exec "$sim/run.sh" "$@"
