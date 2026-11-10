#!/bin/bash
# Build (if needed) and run the Waveshare ESP32-S3-Touch-AMOLED-1.75 simulator.
#   simulator/ws175/run.sh                 the round window and the control panel
#   simulator/ws175/run.sh --headless ...  no window; commands on stdin (sim.help)
# The build goes in simulator/build-sim (build-* is skipped by assemble.sh and save.py).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
build="$here/../build-sim"
if [ ! -f "$build/build.ninja" ]; then
  cmake -S "$here" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo >/dev/null
fi
cmake --build "$build" | grep -E 'error|warning: |FAILED' || true
[ -x "$build/muse_sim_175" ] || { echo "build failed" >&2; exit 1; }
exec "$build/muse_sim_175" "$@"
