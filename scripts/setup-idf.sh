#!/bin/bash
# Installs the exact ESP-IDF the base needs.
set -euo pipefail
. "$(dirname "$0")/env.sh"
dir="$HOME/esp/esp-idf-v6"
[ -d "$dir" ] || git clone -b v6.0.3 --recursive https://github.com/espressif/esp-idf.git "$dir"
"$dir/install.sh" esp32s3
