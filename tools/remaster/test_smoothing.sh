#!/bin/sh
# tools/remaster/test_smoothing.sh: the high-quality round wheel and rounded car bodies. Python tests of the scripts that write their
# data (smooth_wheel.py, smooth_bodies.py; the shipped files are their output), then the renderer side (test/smoothing/main.swift).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${GC_BUILD_DIR:-/tmp/smoothing-test}
mkdir -p "$OUT"
python3 "$HERE/test_smooth_wheel.py"
python3 "$HERE/test_smooth_bodies.py"
swiftc -O -swift-version 5 -o "$OUT/smoothing" "$ROOT"/Rush2049-Mac/Sources/RenderHLE/*.swift "$HERE/test/smoothing/main.swift" \
    -framework Metal -framework CoreGraphics -framework ImageIO 2>/dev/null
"$OUT/smoothing" "$ROOT/Rush2049-Mac/Resources"
