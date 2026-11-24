#!/bin/bash
# Build (if needed) and run the Waveshare ESP32-S3-Touch-AMOLED-1.75 simulator.
#   simulator/ws175/run.sh                 the round window and the control panel
#   simulator/ws175/run.sh --headless ...  no window; commands on stdin (sim.help)
# The build goes in simulator/build-sim (build-* is skipped by assemble.sh and save.py).
#
# With a window it runs as "Muse Simulator.app" (built next to the binary), so
# macOS asks for Bluetooth for the simulator itself: the Muse app on a phone
# pairs with it over the Mac's Bluetooth (--no-ble turns that off). Its console
# stays on this terminal. Headless, or without a terminal, the binary runs
# directly, Bluetooth off unless --ble.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
build="$here/../build-sim"
if [ ! -f "$build/build.ninja" ]; then
  cmake -S "$here" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo >/dev/null
fi
cmake --build "$build" | grep -E 'error|warning: |FAILED' || true
[ -x "$build/muse_sim_175" ] || { echo "build failed" >&2; exit 1; }
app="$build/Muse Simulator.app"
windowed=1
for a in "$@"; do
  case "$a" in --headless|--help|-h|--no-ble) windowed=0 ;; esac
done
[ "${SDL_VIDEODRIVER:-}" = dummy ] && windowed=0
if [ "$windowed" = 1 ] && [ -d "$app" ] && tty -s; then
  t="$(tty)"
  exec open -n -W -a "$app" --stdin "$t" --stdout "$t" --stderr "$t" --args "$@"
fi
exec "$build/muse_sim_175" "$@"
