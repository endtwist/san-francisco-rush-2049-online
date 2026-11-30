#!/bin/sh
# tools/remaster/texpack/test.sh — checks of the texture pack tools and the renderer's pack overlay (no disc data needed):
#   1. test/test_matcher.py: orientations, non-integer / non-uniform scales, sub-rectangles, determinism, selection, alpha
#      test/test_screens.py: the screens set (capture bookkeeping, the committed table, its source sets, the colour bleed)
#      test/test_byname.py: the screens set by name (N64 records and keys, the animation tables, placement, colour fit)
#   2. tools/dc/test_pvrtex.py: the Dreamcast texture decoder (made-up textures; your discs too with RUSH_DC_DISCS=DIR)
#   3. test/pack_layer: RHLETextureCache (Rush2049-Mac RenderHLE) takes a key from the pack before the resources folder
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
# the first python3 with numpy, Pillow and opencv-python (or $PY3)
if [ -z "${PY3:-}" ]; then
  for p in python3.13 /opt/homebrew/bin/python3.13 python3 /opt/homebrew/bin/python3; do
    if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import numpy, PIL, cv2' 2>/dev/null; then PY3=$(command -v "$p"); break; fi
  done
fi
[ -n "${PY3:-}" ] || { echo "error: no python3 with numpy, Pillow and opencv-python (set PY3)"; exit 2; }
OUT=${GC_BUILD_DIR:-/tmp/texpack-test}
mkdir -p "$OUT"
"$PY3" "$HERE/test/test_matcher.py"
"$PY3" "$HERE/test/test_screens.py"
"$PY3" "$HERE/test/test_byname.py"
"$PY3" "$ROOT/tools/dc/test_pvrtex.py"
swiftc -O -swift-version 5 -o "$OUT/pack_layer" "$ROOT"/Rush2049-Mac/Sources/RenderHLE/*.swift "$HERE/test/pack_layer/main.swift" \
    -framework Metal -framework CoreGraphics -framework ImageIO 2>/dev/null
"$OUT/pack_layer"
