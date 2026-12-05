#!/bin/bash
# tools/contact/flicker.sh OUTDIR FIELDS [FRAMES] -- tools/contact/flicker.mjs on this tree's web build (its own port, nice 19), then
# tools/contact/flicker.py on the frames (OUTDIR/flicker.json)
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; WT="$(cd "$HERE/../.." && pwd)"
OUT=$1; FIELDS=$2; FRAMES=${3:-12}
CACHE=${CONTACT_CACHE:-$HOME/Source/rush-2049-online-lanes/contact/cache}; PORT=${CONTACT_PORT:-8097}
export PLAYWRIGHT_DIR=${PLAYWRIGHT_DIR:-$HOME/Source/rush-2049-online-lanes/hostfix/tools/pw}
export PLAYWRIGHT_BROWSERS_PATH=${PLAYWRIGHT_BROWSERS_PATH:-$PLAYWRIGHT_DIR/browsers}
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
(cd "$WT/web" && exec python3 serve.py --port $PORT --dir build > "$OUT/serve.log" 2>&1) &
SRV=$!; sleep 2
cd "$WT" && nice -n 19 node tools/contact/flicker.mjs --url http://127.0.0.1:$PORT/ --script "$CACHE/drive.script" --fields $FIELDS --frames $FRAMES --out "$OUT"
kill $SRV 2>/dev/null; pkill -f "serve.py --port $PORT" 2>/dev/null
"${PY:-python3}" -I "$HERE/flicker.py" "$OUT" "$OUT/flicker.json" --label "$(basename "$OUT")"
