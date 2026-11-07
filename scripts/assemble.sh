#!/bin/bash
# scripts/assemble.sh <gadget>: base + the gadget's patch and overlay, in .work/<gadget>.
set -euo pipefail
. "$(dirname "$0")/env.sh"
g=${1:?usage: assemble.sh <gadget>}
src="$ROOT/gadgets/$g"; out="$ROOT/.work/$g"
[ -d "$src" ] || { echo "no gadget $g"; exit 1; }
mkdir -p "$out"
rsync -a --delete --exclude 'build-*/' --exclude managed_components --exclude dependencies.lock \
  --exclude sdkconfig --exclude fonts/custom/ --exclude 'components/muse/avatar/' "$ROOT/base/" "$out/"
[ -s "$src/base.patch" ] && (cd "$out" && patch -s -p1 < "$src/base.patch")
[ -d "$src/overlay" ] && rsync -a "$src/overlay/" "$out/"
echo "assembled $out"
