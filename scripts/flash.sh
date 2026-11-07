#!/bin/bash
# scripts/flash.sh <gadget> [bench] [USB serial or port]: flash what build.sh built.
set -euo pipefail
. "$(dirname "$0")/env.sh"
g=${1:?usage: flash.sh <gadget> [bench] [serial]}; shift
[ "${1:-}" = bench ] && { export MUSE_BENCH=1; shift; }
cd "$ROOT/.work/$g/esp32"
tools/muse/board.sh flash "$BOARD_PROFILE" ${1:-}
