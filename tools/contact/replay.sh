#!/bin/bash
# tools/contact/replay.sh MODE OUTDIR FIELDS [QUERY] [R2SET] -- the recorded drive played by this tree's web build (tools/parity/replay.mjs)
# on its own port, nice 19: MODE r2 (render2, RUSH_CONTACT_LOG=1: every render2 frame's wheel contacts into OUTDIR/contacts.ndjson) or
# gl (the game's renderer). FIELDS first:step:count. Needs PLAYWRIGHT_DIR (a folder whose node_modules holds playwright) and the drive's
# pad script ($CONTACT_CACHE/drive.script, tools/parity/record.sh).
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; WT="$(cd "$HERE/../.." && pwd)"
MODE=$1; OUT=$2; FIELDS=$3; Q=${4:-}; R2SET=${5:-}
CACHE=${CONTACT_CACHE:-$HOME/Source/rush-2049-online-lanes/contact/cache}
PORT=${CONTACT_PORT:-8097}; W=${CONTACT_W:-1920}; H=${CONTACT_H:-1080}
export PLAYWRIGHT_DIR=${PLAYWRIGHT_DIR:-$HOME/Source/rush-2049-online-lanes/hostfix/tools/pw}
export PLAYWRIGHT_BROWSERS_PATH=${PLAYWRIGHT_BROWSERS_PATH:-$PLAYWRIGHT_DIR/browsers}
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
(cd "$WT/web" && exec python3 serve.py --port $PORT --dir build > "$OUT/serve.log" 2>&1) &
SRV=$!; sleep 2
[ "$MODE" = r2 ] && Q="RUSH_CONTACT_LOG=1${Q:+&$Q}"
cd "$WT" && nice -n 19 node tools/parity/replay.mjs --url http://127.0.0.1:$PORT/ --mode $MODE --script "$CACHE/drive.script" --fields $FIELDS \
  --out "$OUT" --w $W --h $H ${Q:+--query "$Q"} --timeout ${CONTACT_TIMEOUT:-5400} ${R2SET:+--r2set $R2SET}
RC=$?
kill $SRV 2>/dev/null; pkill -f "serve.py --port $PORT" 2>/dev/null
echo "REPLAY_EXIT $RC"
