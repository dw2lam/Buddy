#!/bin/sh
# Host test: routes over the real packs (build them first with
#   .mapwork/venv/bin/python scripts/gen_route_pack.py
# ), then draw them:
#   sh core/buddy_route/test/run.sh [pack dir] [json out dir]
#   .mapwork/venv/bin/python scripts/gen_route_pack.py preview
set -e
cd "$(dirname "$0")"
PACKS=${1:-../../../.mapwork/out}
OUTDIR=${2:-../../../.mapwork/preview/routes}
mkdir -p "$OUTDIR"
OUT=$(mktemp -d "${TMPDIR:-/tmp}/buddy_route.XXXXXX")
trap 'rm -rf "$OUT"' EXIT
cc -std=c11 -D_POSIX_C_SOURCE=200809L -O2 -Wall -Wextra -Werror -I../include \
    test_route.c ../buddy_route.c -lm -o "$OUT/test_route"
"$OUT/test_route" "$PACKS" "$OUTDIR"
