#!/bin/bash
# scripts/flash-base.sh PORT: the unmodified base image. Keeps pairing and Wi-Fi.
set -euo pipefail
. "$(dirname "$0")/env.sh"
cd "$ROOT/firmware/base-image"
python3 -m esptool --chip esp32s3 -p "${1:?usage: flash-base.sh PORT}" -b 460800 write-flash @flash_args
