#!/bin/bash
# tools/online/lobby_shots.sh -- frames of the ONLINE screens showing real lobby data, from the Mac app (NEW, not original
# behaviour; references/front-end-screens.md).
#   tools/online/lobby_shots.sh OUTDIR [SCRIPT...]     (default: every tools/playable/scripts/online-lobby/*.txt)
# For each walk script: a fresh local lobby (online/dev/server.ts, in-memory store, a free port), seeded with bot rooms
# (online/dev/seed-lobby.ts), then the Mac app (Rush2049-Mac/.build/debug/Rush2049; build it first) with RUSH_ONLINE=1,
# RUSH_ONLINE_LOBBY pointing at it, the script as RUSH_BOOT_SCRIPT and one RUSH_SHOT per "# shot FRAME NAME" line.
# PNGs land in OUTDIR/<script>_<name>.png with the app's log next to them. Development frames: never committed.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${1:?usage: lobby_shots.sh OUTDIR [SCRIPT...]}"; shift
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
APP="$ROOT/Rush2049-Mac/.build/debug/Rush2049"
[ -x "$APP" ] || { echo "build the Mac app first (Rush2049-Mac/build.sh)"; exit 1; }
SCRIPTS=("$@"); [ ${#SCRIPTS[@]} -gt 0 ] || SCRIPTS=("$ROOT"/tools/playable/scripts/online-lobby/*.txt)
for s in "${SCRIPTS[@]}"; do
  n=$(basename "$s" .txt)
  PORT=$(( 20000 + RANDOM % 20000 ))
  ( cd "$ROOT/online" && PORT=$PORT exec timeout 240 npx tsx dev/server.ts > "$OUT/${n}_server.log" 2>&1 ) &
  SERVER=$!
  for _ in $(seq 1 50); do curl -sf "http://127.0.0.1:$PORT/api/health" >/dev/null 2>&1 && break; sleep 0.2; done
  ( cd "$ROOT/online" && exec timeout 200 npx tsx dev/seed-lobby.ts --url "http://127.0.0.1:$PORT" --seconds 120 > "$OUT/${n}_seed.log" 2>&1 ) &
  SEED=$!
  for _ in $(seq 1 50); do grep -q "^ROOM .*STUNT JAM" "$OUT/${n}_seed.log" 2>/dev/null && break; sleep 0.2; done
  SHOTS=$(grep -E '^# shot [0-9]+ [a-z_]+' "$s" | awk -v d="$OUT" -v n="$n" '{printf "%s%s:%s/%s_%s.png", sep, $3, d, n, $4; sep=","}')
  RUSH_ONLINE=1 RUSH_ONLINE_LOBBY="http://127.0.0.1:$PORT" RUSH_ONLINE_NAME=TESTER RUSH_PAK=none \
    RUSH_BOOT_SCRIPT="$s" RUSH_SHOT="$SHOTS" RUSH_SHOT_QUIT=1 timeout 180 "$APP" > "$OUT/${n}_app.log" 2>&1 || true
  kill $SEED $SERVER 2>/dev/null || true
  wait $SEED $SERVER 2>/dev/null || true
  echo "$n: $(grep -cE '^\[shot\]' "$OUT/${n}_app.log") shots; $(grep -E '^\[online\] (screen|match)' "$OUT/${n}_app.log" | sed 's/^\[online\] //' | tr '\n' ';')"
done
