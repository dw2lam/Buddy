#!/bin/bash
# scripts/build.sh <gadget> [bench]: assemble and build. bench adds screenshots.
set -euo pipefail
. "$(dirname "$0")/env.sh"
g=${1:?usage: build.sh <gadget> [bench]}
"$ROOT/scripts/assemble.sh" "$g"
[ "${2:-}" = bench ] && export MUSE_BENCH=1
cd "$ROOT/.work/$g/esp32"
tools/muse/board.sh build "$BOARD_PROFILE"
if grep -qE ' error: |build stopped' "/tmp/muse_build_$BOARD_PROFILE.log"; then
  grep -E ' error: ' "/tmp/muse_build_$BOARD_PROFILE.log" | head; exit 1
fi
