#!/bin/bash
# tools/online/lobby_frames.sh -- frames of the ONLINE screens showing real lobby data, rendered headless (NEW, not original
# behaviour; references/front-end-screens.md). The Mac app variant is tools/online/lobby_shots.sh; this one needs no display.
#   GC_BUILD_DIR=/tmp/<key> tools/online/lobby_frames.sh OUTDIR [SCRIPT...]   (default: tools/playable/scripts/online-lobby/*.txt)
# For every "# shot FIELD NAME" line of a walk script: a fresh local lobby (online/dev/server.ts, in-memory store, a free
# port) seeded with bot rooms (online/dev/seed-lobby.ts); the headless runner with --online-lobby (the native development
# bridge), the script's presses, wall-clock pacing from the ONLINE screen on (--realtime-from: the bots act in real time),
# and a native frame dump at FIELD; then rdl_dump + rhle_render (built into $GC_BUILD_DIR/render) make OUTDIR/<script>_<name>.png.
# Development renders of ROM-derived frames: never committed.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${1:?usage: lobby_frames.sh OUTDIR [SCRIPT...]}"; shift
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
GCB="${GC_BUILD_DIR:?set GC_BUILD_DIR}"
RB="$GCB/render"
RES="${RUSH_RESOURCES:-$ROOT/Rush2049-Mac/Resources}"
[ -x "$RB/rhle_render" ] || { make -s -C "$ROOT/game/render" BUILD="$RB" >/dev/null; GC_BUILD_DIR="$RB" sh "$ROOT/tools/render/build_viewer.sh" >/dev/null; }
RUN="$("$ROOT/tools/playable/run" --build-only)"
SCRIPTS=("$@"); [ ${#SCRIPTS[@]} -gt 0 ] || SCRIPTS=("$ROOT"/tools/playable/scripts/online-lobby/*.txt)
SERVER=""; SEED=""
stop_lobby() { kill $SEED $SERVER 2>/dev/null || true; wait $SEED $SERVER 2>/dev/null || true; SERVER=""; SEED=""; }
trap stop_lobby EXIT
for s in "${SCRIPTS[@]}"; do
  n=$(basename "$s" .txt)
  grep -E '^# shot [0-9]+ [a-z_]+' "$s" | while read -r _ _ field shot; do
    PORT=$(( 20000 + RANDOM % 20000 ))
    ( cd "$ROOT/online" && PORT=$PORT exec timeout 120 npx tsx dev/server.ts > "$OUT/${n}_${shot}_server.log" 2>&1 ) &
    SERVER=$!
    for _ in $(seq 1 50); do curl -sf "http://127.0.0.1:$PORT/api/health" >/dev/null 2>&1 && break; sleep 0.2; done
    ( cd "$ROOT/online" && exec timeout 100 npx tsx dev/seed-lobby.ts --url "http://127.0.0.1:$PORT" --seconds 90 > "$OUT/${n}_${shot}_seed.log" 2>&1 ) &
    SEED=$!
    for _ in $(seq 1 50); do grep -q "^ROOM .*STUNT JAM" "$OUT/${n}_${shot}_seed.log" 2>/dev/null && break; sleep 0.2; done
    dump="$OUT/${n}_${shot}.bin"
    timeout 90 "$RUN" --resources "$RES" --online --online-lobby "http://127.0.0.1:$PORT" --online-name TESTER --realtime-from 540 \
        --script "$s" --name "${n}_${shot}" --fields $((field + 5)) --frame-dump-at "$field" "$dump" > "$OUT/${n}_${shot}.log" 2>&1 || true
    stop_lobby
    rm -rf "$OUT/${n}_${shot}_dl"
    "$RB/rdl_dump" "$dump" --task 0 --out "$OUT/${n}_${shot}_dl" --pack -q >/dev/null
    "$RB/rhle_render" "$OUT/${n}_${shot}_dl" "$OUT/${n}_${shot}.png" --resources "$RES" >/dev/null 2>&1
    rm -rf "$OUT/${n}_${shot}_dl" "$dump"
    echo "${n}_${shot} (field $field): $(grep -E '^\[online\] (screen|match|lobby)' "$OUT/${n}_${shot}.log" | tail -2 | sed 's/^\[online\] //' | tr '\n' ' ') -> $OUT/${n}_${shot}.png"
  done
done
