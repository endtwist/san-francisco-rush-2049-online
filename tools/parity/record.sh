#!/bin/bash
# tools/parity/record.sh OUT_PREFIX [max_seconds] — build tools/parity/record.c against the app's bridge (tools/gate/gcb_tool.sh) and record
# the parity drive: OUT_PREFIX.script (the replay) and OUT_PREFIX.json (the trace). nice 19, two compile jobs.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
export GC_BUILD_DIR="${GC_BUILD_DIR:-/tmp/parity-cache/gcb}" JOBS="${JOBS:-2}"
. "$HERE/../gate/gcb_tool.sh"
B="$GC_BUILD_DIR/parity"; mkdir -p "$B"
# the bridge's other parts gcb.c links against (the match, the online hand-off, ...): every GameCoreBridge source but gcb.c itself
EXTRA=$(ls "$APP"/Sources/GameCoreBridge/*.c | grep -v '/gcb\.c$' | tr '\n' ' ')
if [ ! -x "$B/record" ] || [ "$HERE/record.c" -nt "$B/record" ]; then
  [ -f "$GC_BUILD_DIR/appout/libgamecore_app.a" ] && export GCT_NOLIB=${GCT_NOLIB:-1}
  nice -n 19 bash -c ". '$HERE/../gate/gcb_tool.sh'; gcb_tool_build '$B/record' -I'$HERE/../gate' '$HERE/record.c' $EXTRA"
fi
export PP_STUB_QUIET=1 RUSH_RESOURCES="$GCT_RES"
exec nice -n 19 "$B/record" "$@"
