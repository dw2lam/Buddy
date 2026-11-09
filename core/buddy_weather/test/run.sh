#!/bin/sh
# Host test for the parsing half (buddy_weather_parse.c), against real
# Open-Meteo and ip-api responses saved in fixtures/.
#   sh core/buddy_weather/test/run.sh [dir holding cJSON.c and cJSON.h]
# The default is the firmware's managed copy, present after a build.
set -e
cd "$(dirname "$0")"
CJSON=${1:-../../../.work/tamagotchi/esp32/managed_components/espressif__cjson/cJSON}
if [ ! -f "$CJSON/cJSON.c" ]; then
    echo "no cJSON.c in $CJSON; pass a directory holding cJSON 1.7 (cJSON.c, cJSON.h)" >&2
    exit 1
fi
OUT=$(mktemp -d "${TMPDIR:-/tmp}/buddy_weather.XXXXXX")
trap 'rm -rf "$OUT"' EXIT
cc -c -O1 -w -I"$CJSON" "$CJSON/cJSON.c" -o "$OUT/cJSON.o"
cc -std=c11 -O1 -Wall -Wextra -Werror -Ihost -I../include -I"$CJSON" \
    test_weather.c ../buddy_weather_parse.c "$OUT/cJSON.o" -lm -o "$OUT/test_weather"
"$OUT/test_weather"
