#!/bin/sh
# tools/remaster/test_repaint.sh: the renderer side of the repaintable car bodies (test/repaint/main.swift) on a fixture written by
# car_models.write_glb (test/repaint/make_fixture.py), plus the Python tests of car_models.py / car_paint.py. No disc data needed.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
if [ -z "${PY3:-}" ]; then
  for p in python3.13 /opt/homebrew/bin/python3.13 python3 /opt/homebrew/bin/python3; do
    if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import numpy, PIL, scipy' 2>/dev/null; then PY3=$(command -v "$p"); break; fi
  done
fi
[ -n "${PY3:-}" ] || { echo "error: no python3 with numpy, Pillow and scipy (set PY3)"; exit 2; }
OUT=${GC_BUILD_DIR:-/tmp/repaint-test}
rm -rf "$OUT/fixture"; mkdir -p "$OUT/fixture"
"$PY3" "$HERE/test_car_models.py"
"$PY3" "$HERE/test/repaint/make_fixture.py" "$OUT/fixture"
swiftc -O -swift-version 5 -o "$OUT/repaint" "$ROOT"/Rush2049-Mac/Sources/RenderHLE/*.swift "$HERE/test/repaint/main.swift" \
    -framework Metal -framework CoreGraphics -framework ImageIO 2>/dev/null
"$OUT/repaint" "$OUT/fixture"
