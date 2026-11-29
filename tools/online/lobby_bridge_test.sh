#!/bin/bash
# tools/online/lobby_bridge_test.sh -- build tools/online/lobby_bridge_test.c and run it against a fresh local lobby
# (online/dev/server.ts on a free port, the in-memory store; stopped afterwards). Needs `cd online && npm install` once.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${TMPDIR:-/tmp}/lobby_bridge_test.$$"
mkdir -p "$OUT"
GCB="$ROOT/Rush2049-Mac/Sources/GameCoreBridge"
cc -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -I"$GCB" -I"$ROOT/game/boot" -o "$OUT/lobby_bridge_test" \
   "$HERE/lobby_bridge_test.c" "$GCB/online_lobby_client.c" "$ROOT/game/boot/online_link.c" -lpthread
PORT=$(( 20000 + RANDOM % 20000 ))
( cd "$ROOT/online" && PORT=$PORT exec timeout 300 npx tsx dev/server.ts > "$OUT/server.log" 2>&1 ) &
SERVER=$!
trap 'kill $SERVER 2>/dev/null || true; pkill -f "PORT=$PORT" 2>/dev/null || true; rm -rf "$OUT"' EXIT
for _ in $(seq 1 50); do curl -sf "http://127.0.0.1:$PORT/api/health" >/dev/null 2>&1 && break; sleep 0.2; done
timeout 120 "$OUT/lobby_bridge_test" "http://127.0.0.1:$PORT"
